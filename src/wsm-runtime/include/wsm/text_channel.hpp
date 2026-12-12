#pragma once
// P6 N2b: committed text reaches macOS without a TCC grant. A long-lived JXA helper (console-user
// SSH) puts the text on the guest pasteboard, marked transient and concealed, Quince sends
// Command+V through QMP, and the helper restores the pasteboard. Pure parts and the script.
#include <cstddef>
#include <deque>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace wsm::runtime {

inline constexpr size_t kTextMax = 4096;         // bytes of one text (a key, an IBus commit); longer is dropped (security review I1)
inline constexpr int kPasteSettleMs = 150;       // Command+V to the restore (X0 measures it)
inline constexpr int kTextReplyMs = 500;         // the helper's "ok"
inline constexpr int kTextHelperStartMs = 10000;   // the first reply of a new helper: SSH connect and osascript start
inline constexpr int kTextFailFastMs = 5000;      // after a helper failure: text is dropped at once, no new helper (review I1)
inline constexpr size_t kTextQueueMax = 64;      // texts waiting for the helper; more are dropped

// Splits valid UTF-8 on code-point boundaries, at most max_cp code points a chunk.
inline std::vector<std::string> text_chunks(std::string_view utf8, size_t max_cp = 256) {
    std::vector<std::string> out;
    size_t start = 0, cps = 0;
    for (size_t i = 0; i < utf8.size(); ++i) {
        if ((static_cast<unsigned char>(utf8[i]) & 0xC0) == 0x80) continue;   // a continuation byte
        if (cps == max_cp) { out.emplace_back(utf8.substr(start, i - start)); start = i; cps = 0; }
        ++cps;
    }
    if (start < utf8.size()) out.emplace_back(utf8.substr(start));
    return out;
}

// While a text paste runs, input is held in order (Review Focus 3). One segment per pending text:
// the events after text n and before text n+1 go out when text n ends, before text n+1 is pasted.
class InputHold {
public:
    void begin_text() { segs_.emplace_back(); }
    void end_text() {
        if (segs_.empty()) return;
        for (auto& e : segs_.front()) out_.push_back(std::move(e));
        segs_.pop_front();
    }
    bool hold(std::string&& qmp_events) {   // false: nothing pending, qmp_events left as it was
        if (segs_.empty()) return false;
        segs_.back().push_back(std::move(qmp_events));
        return true;
    }
    std::vector<std::string> release() { return std::exchange(out_, {}); }
private:
    std::deque<std::vector<std::string>> segs_;
    std::vector<std::string> out_;
};

inline bool is_modifier_qcode(std::string_view q) {
    return q == "shift" || q == "shift_r" || q == "ctrl" || q == "ctrl_r" || q == "alt" || q == "alt_r" ||
           q == "meta_l" || q == "meta_r";
}

// Command+V with the held modifiers lifted around it (Review Focus 4): meta_l is Command in QEMU.
// These are guest keys: KeyMapper's swap is never applied to them.
inline std::vector<std::pair<std::string, bool>> paste_keys(const std::vector<std::string>& held_modifiers) {
    std::vector<std::pair<std::string, bool>> k;
    for (const auto& m : held_modifiers) k.emplace_back(m, false);
    k.insert(k.end(), {{"meta_l", true}, {"v", true}, {"v", false}, {"meta_l", false}});
    for (const auto& m : held_modifiers) k.emplace_back(m, true);
    return k;
}

// The helper. Commands on stdin, one a line: "S <base64>" saves every pasteboard item and puts the
// text (transient, concealed) there; "R" restores what S saved. Each gets "ok" or "err". At stdin
// EOF it restores, then exits. Input is ASCII (base64), so a chunk never splits a character.
inline constexpr const char* kTextHelperScript = R"JXA(
ObjC.import('AppKit');
var si = $.NSFileHandle.fileHandleWithStandardInput, so = $.NSFileHandle.fileHandleWithStandardOutput;
function out(s) { so.writeData($(s + "\n").dataUsingEncoding($.NSUTF8StringEncoding)); }
var pb = $.NSPasteboard.generalPasteboard, saved = null;
function save() {
  saved = [];
  var items = pb.pasteboardItems;
  for (var i = 0; items && !items.isNil() && i < items.count; i++) {
    var it = items.objectAtIndex(i), types = it.types, copy = $.NSPasteboardItem.alloc.init;
    for (var j = 0; j < types.count; j++) {
      var t = types.objectAtIndex(j), d = it.dataForType(t);
      if (d && !d.isNil()) copy.setDataForType(d, t);
    }
    saved.push(copy);
  }
}
function restore() {
  if (saved === null) return;
  pb.clearContents;
  if (saved.length) pb.writeObjects($(saved));
  saved = null;
}
function put(b64) {
  var d = $.NSData.alloc.initWithBase64EncodedStringOptions(b64, 0);
  var s = (d && !d.isNil()) ? $.NSString.alloc.initWithDataEncoding(d, $.NSUTF8StringEncoding) : null;
  if (!s || s.isNil() || s.length == 0) return false;
  if (saved === null) save();   // a second S keeps the user's items, not our text
  var it = $.NSPasteboardItem.alloc.init;
  it.setStringForType(s, "public.utf8-plain-text");
  it.setDataForType($.NSData.data, "org.nspasteboard.TransientType");
  it.setDataForType($.NSData.data, "org.nspasteboard.ConcealedType");
  pb.clearContents;
  return pb.writeObjects($([it]));
}
var buf = "";
try {
  while (true) {
    var d = si.availableData;
    if (!d || d.isNil() || d.length == 0) break;   // stdin EOF: Quince ended the session
    buf += ObjC.unwrap($.NSString.alloc.initWithDataEncoding(d, $.NSUTF8StringEncoding)) || "";
    var nl;
    while ((nl = buf.indexOf("\n")) >= 0) {
      var l = buf.slice(0, nl); buf = buf.slice(nl + 1);
      if (l.slice(0, 2) == "S ") out(put(l.slice(2)) ? "ok" : "err");
      else if (l == "R") { restore(); out("ok"); }
      else out("err");
    }
    if (buf.length > 65536) break;
  }
} finally { restore(); }
)JXA";

// The remote command: only for this runtime's console user (as the watcher). The script is the
// first bytes on stdin (dd reads exactly them), the commands follow. No text is ever in it.
inline std::string text_helper_command() {
    return "test \"$(stat -f %Su /dev/console)\" = wsm && s=\"$(dd bs=1 count=" +
           std::to_string(std::string_view(kTextHelperScript).size()) +
           " 2>/dev/null)\" && exec osascript -l JavaScript -e \"$s\"";
}

} // namespace wsm::runtime
