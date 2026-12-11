// quince-render-icons <svg> <out dir>: renders hicolor/<n>x<n>/apps/quince.png for the icon sizes
// with the installed gdk-pixbuf SVG loader. Built and run by hand when the SVG changes; the PNGs are committed.
#include <gdk-pixbuf/gdk-pixbuf.h>

#include <cstdio>
#include <filesystem>
#include <string>

int main(int argc, char** argv) {
    if (argc != 3) { std::fprintf(stderr, "usage: quince-render-icons <svg> <out dir>\n"); return 2; }
    for (int n : {16, 32, 48, 64, 128, 256, 512}) {
        GError* err = nullptr;
        GdkPixbuf* pb = gdk_pixbuf_new_from_file_at_size(argv[1], n, n, &err);
        if (!pb) { std::fprintf(stderr, "%s\n", err ? err->message : "load failed"); return 1; }
        const auto dir = std::filesystem::path(argv[2]) / "hicolor" / (std::to_string(n) + "x" + std::to_string(n)) / "apps";
        std::filesystem::create_directories(dir);
        const auto out = (dir / "quince.png").string();
        const bool ok = gdk_pixbuf_save(pb, out.c_str(), "png", &err, nullptr);
        g_object_unref(pb);
        if (!ok) { std::fprintf(stderr, "%s\n", err ? err->message : "save failed"); return 1; }
    }
    return 0;
}
