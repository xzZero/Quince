// P3 L3: document types from Info.plist as MimeType= entries. Pure data; the only files are under $TMPDIR.
#include "wsm/app_registry.hpp"
#include "wsm/doc_types.hpp"
#include "wsm/shell_integration.hpp"

#include <nlohmann/json.hpp>

#include <unistd.h>

#include <cstdlib>
#include <fstream>
#include <iostream>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

namespace fs = std::filesystem;
using namespace wsm::runtime;
using nlohmann::json;
using V = std::vector<std::string>;

static json utis(std::initializer_list<const char*> l) {
    json a = json::array();
    for (auto u : l) a.push_back(u);
    return json::array({{{"LSItemContentTypes", a}}});
}

int main() {
    CHECK(guest_doc_types_command("/Applications/It's.app") ==
          "plutil -extract CFBundleDocumentTypes json -o - '/Applications/It'\\''s.app/Contents/Info.plist'");

    CHECK(valid_mime_type("text/plain") && valid_mime_type("image/svg+xml") && valid_mime_type("application/vnd.a-b.c"));
    CHECK(!valid_mime_type("TEXT/PLAIN") && !valid_mime_type("a/b c") && !valid_mime_type("text/plain;\nExec=x"));
    CHECK(!valid_mime_type("text") && !valid_mime_type("/x") && !valid_mime_type("x/") && !valid_mime_type("a/b/c"));
    CHECK(!valid_mime_type("-a/b") && !valid_mime_type("a/-b") && valid_mime_type(std::string(127, 'a') + "/b"));
    CHECK(!valid_mime_type(std::string(128, 'a') + "/b") && !valid_mime_type("a/b*") && !valid_mime_type(""));

    // TextEdit-like: rtfd is a directory type and is dropped.
    CHECK(mime_types_for(utis({"public.plain-text", "public.rtf", "public.html", "com.apple.rtfd"}), "") ==
          (V{"text/html", "text/plain", "text/rtf"}));
    CHECK(mime_types_for(utis({"com.adobe.pdf", "public.svg-image", "org.openxmlformats.wordprocessingml.document"}), "") ==
          (V{"application/pdf", "application/vnd.openxmlformats-officedocument.wordprocessingml.document", "image/svg+xml"}));

    // Extensions through globs2: the highest weight wins; unknown extensions give nothing.
    const std::string globs = "# comment\n10:text/x-other:*.md\n50:text/markdown:*.md\n50:text/plain:*.txt\n50:image/png:*.PNG:cs\n";
    json ext = json::array({{{"CFBundleTypeExtensions", json::array({"md"})}}});
    CHECK(mime_types_for(ext, globs) == (V{"text/markdown"}));
    CHECK(mime_types_for(json::array({{{"CFBundleTypeExtensions", json::array({"nope", "*", "a/b", ".txt", "x\ny"})}}}), globs) == (V{"text/plain"}));
    CHECK(mime_types_for(ext, "").empty());

    // mime_type_rejected
    CHECK(mime_types_for(json::array({{{"CFBundleTypeMIMETypes", json::array({"text/plain;\nExec=x", "TEXT/PLAIN", "a/b c"})}}}), "").empty());
    CHECK(mime_types_for(json::array({{{"CFBundleTypeMIMETypes", json::array({"text/csv", 7, "text/csv"})}}}), "") == (V{"text/csv"}));

    // Generic types, junk shapes.
    CHECK(mime_types_for(utis({"public.data", "public.item", "public.content", "public.text"}), "").empty());
    CHECK(mime_types_for(json::array({{{"CFBundleTypeMIMETypes", json::array({"*", "*/*", "application/octet-stream", "inode/directory", "inode/x"})}}}), "").empty());
    CHECK(mime_types_for(json::object(), "").empty() && mime_types_for(json::array({1, "x", nullptr}), "").empty());
    CHECK(mime_types_for(json::array({{{"LSItemContentTypes", "public.rtf"}}}), "").empty());

    // At most 64, sorted, unique.
    json many = json::array();
    for (int i = 0; i < 100; ++i) many.push_back("application/x-t" + std::string(i < 10 ? "0" : "") + std::to_string(i));
    many.push_back("application/x-t05");
    const auto cut = mime_types_for(json::array({{{"CFBundleTypeMIMETypes", many}}}), "");
    CHECK(cut.size() == 64 && std::is_sorted(cut.begin(), cut.end()) && cut.front() == "application/x-t00");
    // Over 256 KiB gives nothing (the cap is on the text).
    CHECK(mime_types_from_plist_text(std::string(300 * 1024, ' ') + "[]", "").empty());
    CHECK(mime_types_from_plist_text("not json", "").empty());
    CHECK(mime_types_from_plist_text(utis({"public.rtf"}).dump(), "") == (V{"text/rtf"}));
    // Deep nesting from the guest: refused before it is parsed, no stack overflow (100k levels).
    CHECK(mime_types_from_plist_text(std::string(100000, '[') + std::string(100000, ']'), "").empty());
    CHECK(mime_types_from_plist_text(std::string(100000, '['), "").empty());
    CHECK(mime_types_from_plist_text("[{\"LSItemContentTypes\":[\"public.rtf\"],\"x\":\"[[[[[[[[[[[[[[[[[[[[[[[[\"}]", "") == (V{"text/rtf"}));   // brackets in strings do not count
    // Types that would make the app a candidate for links or content kinds are dropped.
    CHECK(mime_types_for(json::array({{{"CFBundleTypeMIMETypes", json::array({"x-scheme-handler/http", "x-content/audio-cdda", "text/csv"})}}}), "") == (V{"text/csv"}));
    // The depth scan and escapes: \" does not end a string, \\ before the quote does.
    {
        const std::string deep = std::string(100000, '[') + std::string(100000, ']');
        CHECK(!json_depth_ok("[\"\\\"\"," + deep + "]", 16));          // ["\"",[[[...]]]]
        CHECK(!json_depth_ok("[\"a\\\\\"," + deep + "]", 16));         // ["a\\",[[[...]]]]
        CHECK(json_depth_ok("[\"\\\"[[[[[[[[[[[[[[[[[[[[\"]", 16));    // ["\"[[[[..."] is shallow
        CHECK(mime_types_from_plist_text("[{\"LSItemContentTypes\":[\"public.rtf\"],\"x\":\"\\\"[[[[[[[[[[[[[[[[[[[[[[\"}]", "") == (V{"text/rtf"}));
    }

    const char* tmp = std::getenv("TMPDIR");
    const fs::path base = fs::absolute(fs::path(tmp && *tmp ? tmp : ".")) / ("quince-doctypes-" + std::to_string(::getpid()));
    fs::remove_all(base);
    fs::create_directories(base);

    // Registry round trip; an old apps.json without the field loads with {}.
    {
        AppRegistry reg((base / "apps.json").string());
        AppBundleInfo a;
        a.id = "com.apple.TextEdit";
        a.mime_types = {"text/html", "text/plain"};
        reg.upsert(a);
        AppBundleInfo b;
        b.id = "com.example.plain";
        reg.upsert(b);
        CHECK(reg.save());
        AppRegistry again((base / "apps.json").string());
        CHECK(again.load());
        AppBundleInfo got;
        CHECK(again.find("com.apple.TextEdit", got) && got.mime_types == a.mime_types);
        CHECK(again.find("com.example.plain", got) && got.mime_types.empty());
    }
    {
        std::ofstream(base / "old.json") << R"([{"id":"com.old.app","name":"Old"}])";
        AppRegistry old((base / "old.json").string());
        CHECK(old.load());
        AppBundleInfo got;
        CHECK(old.find("com.old.app", got) && got.mime_types.empty());
        std::ofstream(base / "evil.json") << R"([{"id":"com.e.app","mime_types":["text/plain","bad type","a/b;\nExec=x",5]}])";
        AppRegistry evil((base / "evil.json").string());
        CHECK(evil.load() && evil.find("com.e.app", got) && got.mime_types == (V{"text/plain"}));
    }

    // The launcher line: the sorted list joined with ';' and a final ';'.
    {
        LauncherPaths lp;
        lp.apps_dir = base / "applications";
        lp.launcher_exe = "/opt/quince-launch";
        AppBundleInfo a;
        a.id = "com.apple.TextEdit";
        a.name = "TextEdit";
        a.mime_types = {"text/rtf", "text/html", "text/plain", "text/html"};
        sync_app_launchers(lp, {a}, {}, {}, [](const std::vector<std::string>&) { return 0; });
        std::ifstream f(lp.apps_dir / "quince.com.apple.TextEdit.desktop");
        const std::string text((std::istreambuf_iterator<char>(f)), {});
        CHECK(text.find("\nMimeType=text/html;text/plain;text/rtf;\n") != std::string::npos);
    }
    // L2 review: an app whose icon is a fallback outside hicolor gets Icon=<absolute path>.
    {
        LauncherPaths lp;
        lp.apps_dir = base / "d2/applications";
        lp.icons_dir = base / "d2/icons/hicolor";
        lp.launcher_exe = "/opt/quince-launch";
        AppBundleInfo a;
        a.id = "com.odd.app";
        a.name = "Odd";
        const fs::path own = lp.icons_dir.parent_path().parent_path() / "quince/icons/com.odd.app.png";
        sync_app_launchers(lp, {a}, {}, {}, [](const std::vector<std::string>&) { return 0; });
        auto read = [&] { std::ifstream f(lp.apps_dir / "quince.com.odd.app.desktop"); return std::string((std::istreambuf_iterator<char>(f)), {}); };
        CHECK(read().find("\nIcon=quince.com.odd.app\n") != std::string::npos);
        sync_app_launchers(lp, {a}, [&](const std::string&) { fs::create_directories(own.parent_path()); std::ofstream(own) << "x"; }, {},
                           [](const std::vector<std::string>&) { return 0; });
        CHECK(read().find("\nIcon=" + own.string() + "\n") != std::string::npos);
    }
    fs::remove_all(base);
    std::cout << "quince_doc_types_tests passed\n";
    return 0;
}
