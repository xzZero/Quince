// quince-manager (P3 M1): the Linux twin of WSMac's WebView2 Manager host. One AdwApplication
// primary (a second start is forwarded to it), a WebKitWebView on quince://app/, which proxies to
// quinced and adds the API token itself (the page never sees it, WSMac TD-01), the page bridge,
// native drop-to-install (TD-34) and the L-326 quit wait. Display-free logic: manager_logic.cpp.
#include "manager_logic.hpp"

#include "wsm/api_client.hpp"
#include "wsm/api_listener.hpp"
#include "wsm/api_token.hpp"
#include "wsm/paths.hpp"
#include "wsm/product.hpp"
#include "wsm/runtime_password.hpp"
#include "wsm/runtime_sockets.hpp"
#include "wsm/single_instance.hpp"
#include "wsm/version.hpp"
#include "wsm/vm_paths.hpp"

#include <adwaita.h>
#include <webkit/webkit.h>

#include <nlohmann/json.hpp>

#include <chrono>
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

namespace {

using json = nlohmann::json;
using namespace wsm::manager;

constexpr guint kTickMs = 250;
constexpr uint32_t kStartLimitMs = 90000;    // beta.1's start wait while quinced quits
constexpr uint64_t kQuitLimitMs = 240000;    // the unit's TimeoutStopSec
constexpr size_t kMaxBody = 16u << 20;

enum class Phase { Idle, Starting, Running, Quitting, GaveUp };

// One per process: GApplication keeps one primary, and every callback below runs on its main loop.
struct Manager {
    GtkWindow* window = nullptr;
    WebKitWebView* view = nullptr;
    GtkStack* stack = nullptr;
    AdwStatusPage* status = nullptr;
    GtkWidget* retry = nullptr;
    std::string root, run_dir;
    std::string token;   // memory only: never logged, never given to the page
    std::string page;    // --page <hash>
    Phase phase = Phase::Idle;
    bool reopen = false;
    bool password_busy = false;
    gint64 wait_start = 0;
    guint timer = 0;
} g;

uint64_t waited_ms() { return static_cast<uint64_t>((g_get_monotonic_time() - g.wait_start) / 1000); }

std::string proc_exe(pid_t pid) {
    std::error_code ec;
    return std::filesystem::read_symlink("/proc/" + std::to_string(pid) + "/exe", ec).string();
}

bool quitting() { return quinced_quitting(g.run_dir, proc_exe); }

// Runs work(data) on a GLib thread-pool thread, then done(data) on the main loop.
template <class D>
struct Job { D data; void (*work)(D&); void (*done)(D&); };

template <class D>
void off_main(GObject* source, D data, void (*work)(D&), void (*done)(D&)) {
    GTask* task = g_task_new(source, nullptr, [](GObject*, GAsyncResult* res, gpointer) {
        auto* j = static_cast<Job<D>*>(g_task_get_task_data(G_TASK(res)));
        j->done(j->data);
    }, nullptr);
    g_task_set_task_data(task, new Job<D>{std::move(data), work, done}, [](gpointer p) { delete static_cast<Job<D>*>(p); });
    g_task_run_in_thread(task, [](GTask* t, gpointer, gpointer d, GCancellable*) {
        auto* j = static_cast<Job<D>*>(d);
        j->work(j->data);
        g_task_return_boolean(t, TRUE);
    });
    g_object_unref(task);
}

void show_status(const char* title, const std::string& description, bool retry) {
    adw_status_page_set_title(g.status, title);
    adw_status_page_set_description(g.status, description.empty() ? nullptr : description.c_str());
    gtk_widget_set_visible(g.retry, retry);
    gtk_stack_set_visible_child_name(g.stack, "status");
}

// To the page: window.quinceHost.receive(<json>).
void receive(const json& j) {
    if (!g.view) return;
    const std::string js = "window.quinceHost.receive(" + j.dump(-1, ' ', false, json::error_handler_t::replace) + ")";
    webkit_web_view_evaluate_javascript(g.view, js.c_str(), -1, nullptr, nullptr, nullptr, nullptr, nullptr);
}

// ---------- Start (beta.1 manager_start_action, J24) ----------

struct Connect { std::string root, error, token; bool ready = false; };

void connect_service() {
    show_status("Starting Quince…", {}, false);
    off_main<Connect>(nullptr, Connect{g.root}, [](Connect& c) {
        const uint16_t port = wsm::core::api_port();
        c.error = wsm::api::ensure_service(wsm::core::exe_dir(), port);
        if (!c.error.empty()) return;
        // quinced writes the token on its first start: wait for it (at most 5 s, as beta.1). It goes
        // only to this install's quinced, run by this user, on the API port.
        for (int i = 0; i < 50 && c.token.empty(); ++i) {
            if (auto t = wsm::core::read_api_token(c.root);
                t && (wsm::core::verify_api_listener(wsm::core::sibling_daemon_exe(), port) ||
                      // AppImage: the unit's quinced runs from another FUSE mount (as ensure_service).
                      wsm::api::listener_is_unit(wsm::core::tcp_listener_owners(port), wsm::api::unit_main_pid)))
                c.token = *t;
            else std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        if (c.token.empty()) { c.error = "The API token was not found."; return; }
        // L-302: the ready marker of the instance quinced works on.
        if (auto inst = wsm::api::service_instance(c.token, port)) wsm::runtime::set_active_instance(*inst);
        std::error_code ec;
        c.ready = std::filesystem::exists(wsm::runtime::active_vm(c.root).ready_marker(), ec);
    }, [](Connect& c) {
        if (c.token.empty()) {
            g.phase = Phase::GaveUp;
            show_status("Quince's service didn't start", c.error, true);
            return;
        }
        g.token = std::move(c.token);
        g.phase = Phase::Running;
        std::string uri = c.ready ? "quince://app/" : "quince://app/setup";
        if (c.ready && !g.page.empty()) uri += "#" + g.page;
        webkit_web_view_load_uri(g.view, uri.c_str());
        gtk_stack_set_visible_child_name(g.stack, "web");
    });
}

gboolean start_tick(gpointer) {
    switch (wsm::core::manager_start_action(true, quitting(), static_cast<uint32_t>(waited_ms()), kStartLimitMs)) {
        case wsm::core::ManagerStart::Wait:
            show_status("Quince is closing, will reopen…", {}, false);
            return G_SOURCE_CONTINUE;
        case wsm::core::ManagerStart::GiveUp:
            g.timer = 0;
            g.phase = Phase::GaveUp;
            show_status("Quince is still closing. Start it again when it has finished.", {}, true);
            return G_SOURCE_REMOVE;
        default:   // Run (Activate cannot happen: this process is the primary)
            g.timer = 0;
            connect_service();
            return G_SOURCE_REMOVE;
    }
}

void start_step() {
    if (g.timer || g.phase == Phase::Starting) return;
    g.phase = Phase::Starting;
    g.token.clear();
    g.wait_start = g_get_monotonic_time();
    if (start_tick(nullptr)) g.timer = g_timeout_add(kTickMs, start_tick, nullptr);
}

// ---------- Quit (L-326) ----------

gboolean quit_tick(gpointer) {
    switch (quit_next(!quitting(), g.reopen, waited_ms(), kQuitLimitMs)) {
        case QuitNext::Wait: return G_SOURCE_CONTINUE;
        case QuitNext::Exit:
            g.timer = 0;
            g_application_quit(g_application_get_default());
            return G_SOURCE_REMOVE;
        case QuitNext::Restart:   // started again during the quit: quinced is gone, start it anew
            g.timer = 0;
            g.reopen = false;
            g.phase = Phase::Idle;
            start_step();
            return G_SOURCE_REMOVE;
        case QuitNext::GiveUp:
            g.timer = 0;
            g.phase = Phase::GaveUp;
            show_status("Quince is still closing. Start it again when it has finished.", {}, false);
            return G_SOURCE_REMOVE;
    }
    return G_SOURCE_REMOVE;
}

struct Quit { std::string token; int status = 0; };

void quit_quince() {
    if (g.phase != Phase::Running) return;
    g.phase = Phase::Quitting;
    show_status("Quince is closing…", "Quince's macOS is shutting down.", false);
    off_main<Quit>(nullptr, Quit{g.token}, [](Quit& q) {
        q.status = wsm::api::request("POST", "/api/quit", q.token, "{}", 10000, wsm::core::api_port()).status;
    }, [](Quit& q) {
        if (q.status != 0 && (q.status < 200 || q.status > 299)) {   // refused: stay
            g.phase = Phase::Running;
            g.reopen = false;
            gtk_stack_set_visible_child_name(g.stack, "web");
            return;
        }
        // quinced wrote its marker before answering; no answer means no quinced: nothing to wait for.
        g.wait_start = g_get_monotonic_time();
        if (quit_tick(nullptr)) g.timer = g_timeout_add(kTickMs, quit_tick, nullptr);
    });
}

// ---------- quince:// proxy ----------

// No inline scripts in index.html or setup.html; inline styles (style="") are used. No frames, no objects.
constexpr const char* kManagerCsp = "default-src quince:; connect-src quince:; img-src quince: data:; "
                                    "style-src quince: 'unsafe-inline'; frame-src 'none'; object-src 'none'; base-uri 'none'";

struct Proxy {
    WebKitURISchemeRequest* request;   // kept alive by the GTask (its source object)
    std::string method, path, content_type, token;
    GInputStream* body;                // owned
    std::string error;
    wsm::api::Reply reply;
};

void on_scheme(WebKitURISchemeRequest* request, gpointer) {
    const auto path = api_path_for(webkit_uri_scheme_request_get_uri(request));
    const char* method = webkit_uri_scheme_request_get_http_method(request);
    SoupMessageHeaders* headers = webkit_uri_scheme_request_get_http_headers(request);
    const char* ct = headers ? soup_message_headers_get_one(headers, "Content-Type") : nullptr;
    // No page header is forwarded: wsm::api::request builds its own (Cookie, Origin, Referer and a
    // page Authorization are dropped by construction).
    off_main<Proxy>(G_OBJECT(request),
        Proxy{request, method ? method : "GET", path.value_or(""), ct ? ct : "", g.token,
              webkit_uri_scheme_request_get_http_body(request), {}, {}},
        [](Proxy& p) {
            std::string body;
            if (p.body) {
                char buf[65536];
                gsize n = 0;
                while (body.size() <= kMaxBody && g_input_stream_read_all(p.body, buf, sizeof buf, &n, nullptr, nullptr) && n > 0)
                    body.append(buf, n);
                g_object_unref(p.body);
                p.body = nullptr;
            }
            p.error = proxy_request_error({p.method, p.path, p.content_type, body.size()});
            if (p.error.empty())
                p.reply = wsm::api::request(p.method, p.path, p.token, body, 30000, wsm::core::api_port());
        },
        [](Proxy& p) {
            int status = p.reply.status;
            std::string body = std::move(p.reply.body), type = p.reply.content_type;
            if (!p.error.empty()) {
                status = std::stoi(p.error);
                body = json{{"ok", false}, {"error", "Refused by the Manager (" + p.error + ")."}}.dump();
                type = "application/json";
            } else if (status == 0) {
                status = 502;
                body = json{{"ok", false}, {"error", "Quince's service did not answer."}}.dump();
                type = "application/json";
            }
            GBytes* bytes = g_bytes_new(body.data(), body.size());
            GInputStream* stream = g_memory_input_stream_new_from_bytes(bytes);
            WebKitURISchemeResponse* resp = webkit_uri_scheme_response_new(stream, static_cast<gint64>(body.size()));
            webkit_uri_scheme_response_set_status(resp, static_cast<guint>(status), nullptr);
            webkit_uri_scheme_response_set_content_type(resp, type.empty() ? "application/octet-stream" : type.c_str());
            // The page loads, fetches and frames nothing outside quince:. A header, not a <meta>: the same
            // pages served over http by quinced (a plain browser) keep working.
            if (type.rfind("text/html", 0) == 0) {
                SoupMessageHeaders* h = soup_message_headers_new(SOUP_MESSAGE_HEADERS_RESPONSE);
                soup_message_headers_append(h, "Content-Security-Policy", kManagerCsp);
                webkit_uri_scheme_response_set_http_headers(resp, h);   // takes ownership
            }
            webkit_uri_scheme_request_finish_with_response(p.request, resp);
            g_object_unref(resp);
            g_object_unref(stream);
            g_bytes_unref(bytes);
        });
}

// ---------- bridge ----------

struct Password { std::string root, token, action, value; bool ok = false; };

void password_result(Password& p) {
    g.password_busy = false;
    json j{{"type", "runtimePassword"}, {"action", p.action}, {"ok", p.ok}};
    j[p.ok && p.action == "get" ? "password" : "message"] = p.value;
    receive(j);
}

// Wakes the runtime first, so a change never fails only because it was paused (beta.1 wake_runtime),
// and follows the instance quinced works on (L-302).
void wake_runtime(const Password& p) {
    const uint16_t port = wsm::core::api_port();
    if (auto inst = wsm::api::service_instance(p.token, port)) wsm::runtime::set_active_instance(*inst);
    wsm::api::run_job("/api/vm/start", json::object(), p.token, 180000, port);
}

void password_message(const BridgeMsg& m) {
    Password p{g.root, g.token, m.kind == BridgeMsg::PasswordGet ? "get" : "set", {}};
    if (g.password_busy) {
        p.value = "A password change is in progress.";
        receive(json{{"type", "runtimePassword"}, {"action", p.action}, {"ok", false}, {"message", p.value}});
        return;
    }
    if (m.kind == BridgeMsg::PasswordSet) {
        if (m.arg.size() > 256) {
            receive(json{{"type", "runtimePassword"}, {"action", "set"}, {"ok", false}, {"message", "Use a password of at most 256 characters."}});
            return;
        }
        for (unsigned char c : m.arg)
            if (c < 32 || c > 126) {
                receive(json{{"type", "runtimePassword"}, {"action", "set"}, {"ok", false},
                             {"message", "Use standard printable characters without line breaks."}});
                return;
            }
        p.value = m.arg;
    }
    g.password_busy = true;
    off_main<Password>(nullptr, std::move(p), [](Password& p) {
        std::string error;
        try {
            if (p.action == "get") {
                std::string pw;
                // An interrupted change: ask macOS which password it accepts before showing one.
                if (wsm::runtime::runtime_password_pending(p.root)) {
                    wake_runtime(p);
                    if (!wsm::runtime::reconcile_runtime_password(p.root, error)) { p.value = error; return; }
                }
                p.ok = wsm::runtime::read_runtime_password(p.root, pw, error);
                p.value = p.ok ? pw : error;
            } else {
                wake_runtime(p);
                p.ok = wsm::runtime::change_runtime_password(p.root, p.value, error);
                p.value = p.ok ? std::string() : error;
            }
        } catch (...) {
            p.ok = false;
            p.value = "The password change stopped unexpectedly. Check the runtime and any pending password file before retrying.";
        }
    }, password_result);
}

void on_bridge(WebKitUserContentManager*, JSCValue* value, gpointer) {
    // Only the Manager's own page talks to the host. The UI process is not told which frame sent a
    // message; on_decide_policy lets no frame load anything but quince://app/, so every sender is ours.
    if (!g.view || !jsc_value_is_string(value) || navigation(webkit_web_view_get_uri(g.view) ? webkit_web_view_get_uri(g.view) : "", false) != Nav::Load)
        return;
    char* raw = jsc_value_to_string(value);
    const BridgeMsg m = parse_bridge(raw ? raw : "");
    g_free(raw);
    switch (m.kind) {
        case BridgeMsg::Capabilities:
            receive(json{{"type", "runtimePassword"}, {"action", "capabilities"}, {"ok", true}, {"message", ""}});
            break;
        case BridgeMsg::PasswordGet:
        case BridgeMsg::PasswordSet: password_message(m); break;
        case BridgeMsg::Theme:
            adw_style_manager_set_color_scheme(adw_style_manager_get_default(),
                m.arg == "light" ? ADW_COLOR_SCHEME_FORCE_LIGHT : m.arg == "dark" ? ADW_COLOR_SCHEME_FORCE_DARK : ADW_COLOR_SCHEME_DEFAULT);
            break;
        case BridgeMsg::Quit: quit_quince(); break;
        case BridgeMsg::Ignore: break;
    }
}

constexpr const char* kBridgeScript = R"JS(
(() => {
  const events = new EventTarget();
  Object.defineProperty(window, "quinceHost", { value: Object.freeze({
    postMessage: (s) => window.webkit.messageHandlers.quince.postMessage(String(s)),
    receive: (data) => events.dispatchEvent(new MessageEvent("message", { data })),
    addEventListener: (t, f) => events.addEventListener(t, f),
    removeEventListener: (t, f) => events.removeEventListener(t, f),
  }) });
})();
)JS";

// ---------- navigation and drop ----------

gboolean on_decide_policy(WebKitWebView*, WebKitPolicyDecision* decision, WebKitPolicyDecisionType type, gpointer) {
    if (type == WEBKIT_POLICY_DECISION_TYPE_RESPONSE) return FALSE;
    WebKitNavigationAction* action = webkit_navigation_policy_decision_get_navigation_action(WEBKIT_NAVIGATION_POLICY_DECISION(decision));
    const char* uri = webkit_uri_request_get_uri(webkit_navigation_action_get_request(action));
    const Nav nav = navigation(uri ? uri : "", webkit_navigation_action_is_user_gesture(action));
    if (nav == Nav::Load && type == WEBKIT_POLICY_DECISION_TYPE_NAVIGATION_ACTION) {
        webkit_policy_decision_use(decision);
    } else {
        if (nav == Nav::External) {
            GtkUriLauncher* launcher = gtk_uri_launcher_new(uri);
            gtk_uri_launcher_launch(launcher, g.window, nullptr, nullptr, nullptr);
            g_object_unref(launcher);
        }
        webkit_policy_decision_ignore(decision);
    }
    return TRUE;
}

gboolean on_drop(GtkDropTarget*, const GValue* value, double, double, gpointer) {
    if (g.phase != Phase::Running) return FALSE;
    GSList* files = gdk_file_list_get_files(static_cast<GdkFileList*>(g_value_get_boxed(value)));
    for (GSList* f = files; f; f = f->next) {
        char* path = g_file_get_path(G_FILE(f->data));
        if (!path) continue;
        // The host only forwards the path; the page runs the one install and shows its result.
        if (drop_path_ok(path)) receive(json{{"installPath", std::string(path)}});
        g_free(path);
    }
    g_slist_free(files);
    return TRUE;
}

// ---------- window and application ----------

void build_window(GtkApplication* app) {
    WebKitWebContext* ctx = webkit_web_context_get_default();
    webkit_web_context_register_uri_scheme(ctx, "quince", on_scheme, nullptr, nullptr);
    WebKitSecurityManager* sm = webkit_web_context_get_security_manager(ctx);
    webkit_security_manager_register_uri_scheme_as_secure(sm, "quince");
    webkit_security_manager_register_uri_scheme_as_cors_enabled(sm, "quince");

    WebKitUserContentManager* ucm = webkit_user_content_manager_new();
    webkit_user_content_manager_register_script_message_handler(ucm, "quince", nullptr);
    g_signal_connect(ucm, "script-message-received::quince", G_CALLBACK(on_bridge), nullptr);
    WebKitUserScript* script = webkit_user_script_new(kBridgeScript, WEBKIT_USER_CONTENT_INJECT_TOP_FRAME,
                                                      WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START, nullptr, nullptr);
    webkit_user_content_manager_add_script(ucm, script);
    webkit_user_script_unref(script);

    g.view = WEBKIT_WEB_VIEW(g_object_new(WEBKIT_TYPE_WEB_VIEW, "web-context", ctx, "user-content-manager", ucm, nullptr));
    g_object_unref(ucm);
    // Final review M8: what the page may do, set here rather than left to WebKit's defaults.
    WebKitSettings* settings = webkit_web_view_get_settings(g.view);
    webkit_settings_set_allow_file_access_from_file_urls(settings, FALSE);
    webkit_settings_set_allow_universal_access_from_file_urls(settings, FALSE);
    webkit_settings_set_allow_top_navigation_to_data_urls(settings, FALSE);
    webkit_settings_set_javascript_can_open_windows_automatically(settings, FALSE);
#ifdef NDEBUG
    webkit_settings_set_enable_developer_extras(settings, FALSE);
#else
    webkit_settings_set_enable_developer_extras(settings, TRUE);   // debug builds: the inspector
#endif
    g_signal_connect(g.view, "decide-policy", G_CALLBACK(on_decide_policy), nullptr);
    g_signal_connect(g.view, "context-menu", G_CALLBACK(+[](WebKitWebView*, WebKitContextMenu*, gpointer) -> gboolean { return TRUE; }), nullptr);
    // Native drop (TD-34): the page cannot fake one, and it never sees more than the path.
    GtkDropTarget* drop = gtk_drop_target_new(GDK_TYPE_FILE_LIST, GDK_ACTION_COPY);
    gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(drop), GTK_PHASE_CAPTURE);
    g_signal_connect(drop, "drop", G_CALLBACK(on_drop), nullptr);
    gtk_widget_add_controller(GTK_WIDGET(g.view), GTK_EVENT_CONTROLLER(drop));

    g.status = ADW_STATUS_PAGE(adw_status_page_new());
    g.retry = gtk_button_new_with_label("Retry");
    gtk_widget_set_halign(g.retry, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(g.retry, "pill");
    gtk_widget_add_css_class(g.retry, "suggested-action");
    g_signal_connect(g.retry, "clicked", G_CALLBACK(+[](GtkButton*, gpointer) { start_step(); }), nullptr);
    adw_status_page_set_child(g.status, g.retry);

    g.stack = GTK_STACK(gtk_stack_new());
    gtk_stack_add_named(g.stack, GTK_WIDGET(g.view), "web");
    gtk_stack_add_named(g.stack, GTK_WIDGET(g.status), "status");

    GtkWidget* toolbar = adw_toolbar_view_new();
    adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(toolbar), adw_header_bar_new());
    adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(toolbar), GTK_WIDGET(g.stack));

    GtkWidget* win = adw_application_window_new(app);
    adw_application_window_set_content(ADW_APPLICATION_WINDOW(win), toolbar);
    g.window = GTK_WINDOW(win);
    gtk_window_set_title(g.window, "Quince");
    gtk_window_set_default_size(g.window, 1100, 720);
}

void on_activate(GApplication* app) {
    if (!g.window) {
        g.root = wsm::core::resolve_wsm_root();
        g.run_dir = g.root.empty() ? std::string() : wsm::runtime::runtime_socket_dir(g.root);
        build_window(GTK_APPLICATION(app));
    }
    gtk_window_present(g.window);
    switch (g.phase) {
        case Phase::Idle:
        case Phase::GaveUp: start_step(); break;
        case Phase::Quitting: g.reopen = true; break;   // started again: reopen once quinced is gone
        case Phase::Running:
            if (!g.page.empty()) webkit_web_view_load_uri(g.view, ("quince://app/#" + g.page).c_str());
            break;
        case Phase::Starting: break;
    }
}

bool valid_page(std::string_view p) {
    if (p.empty() || p.size() > 64) return false;
    for (char c : p) if (!g_ascii_isalnum(c) && c != '-' && c != '_') return false;
    return true;
}

int on_command_line(GApplication* app, GApplicationCommandLine* cl) {
    int argc = 0;
    char** argv = g_application_command_line_get_arguments(cl, &argc);
    g.page.clear();
    for (int i = 1; i + 1 < argc; ++i)
        if (std::string_view(argv[i]) == "--page" && valid_page(argv[i + 1])) g.page = argv[++i];
    g_strfreev(argv);
    g_application_activate(app);
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    // Before GTK: no display needed (the CI smoke).
    if (argc == 2 && std::string_view(argv[1]) == "--version") {
        std::cout << wsm::kWsmVersion << "\n";
        return 0;
    }
    AdwApplication* app = adw_application_new(wsm::product::kManagerAppId, G_APPLICATION_HANDLES_COMMAND_LINE);
    g_signal_connect(app, "activate", G_CALLBACK(on_activate), nullptr);
    g_signal_connect(app, "command-line", G_CALLBACK(on_command_line), nullptr);
    const int rc = g_application_run(G_APPLICATION(app), argc, argv);
    g_object_unref(app);
    return rc;
}
