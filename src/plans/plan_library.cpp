#include "plans/plan_library.h"

#include "plans/plan_geometry.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <map>
#include <set>

namespace plans {

namespace fs = std::filesystem;

namespace {
std::string normal(const fs::path& p) { return fs::absolute(p).lexically_normal().string(); }

std::string categoryOf(const fs::path& root, const fs::path& dir) {
    const fs::path rel = dir.lexically_relative(root);
    const std::string s = rel.generic_string();
    return (s.empty() || s == ".") ? std::string() : s;
}

// Hidden folders (.git, .cache…) are not categories.
bool hidden(const fs::path& rel) {
    for (const fs::path& part : rel)
        if (!part.empty() && part.string()[0] == '.' && part != "." && part != "..") return true;
    return false;
}

std::string rebase(const std::string& ref, const std::string& from, const std::string& to) {
    if (ref.empty() || fs::path(ref).is_absolute()) return ref;
    return relativeRefPath(to, normal(resolveRefPath(from, ref)));
}
} // namespace

std::vector<TemplateInfo> scanTemplates(const std::string& root) {
    std::vector<TemplateInfo> out;
    std::error_code ec;
    if (root.empty() || !fs::is_directory(root, ec)) return out;
    const fs::path r = fs::path(normal(root));
    for (fs::recursive_directory_iterator it(r, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
        const fs::path rel = it->path().lexically_relative(r);
        if (hidden(rel)) { if (it->is_directory(ec)) it.disable_recursion_pending(); continue; }
        if (!it->is_regular_file(ec) || it->path().extension() != ".plan") continue;
        out.push_back({ normal(it->path()), categoryOf(r, it->path().parent_path()), it->path().stem().string() });
    }
    std::sort(out.begin(), out.end(), [](const TemplateInfo& a, const TemplateInfo& b) {
        return a.category != b.category ? a.category < b.category : a.name < b.name;
    });
    return out;
}

std::vector<std::string> scanCategories(const std::string& root) {
    std::vector<std::string> out;
    std::error_code ec;
    if (root.empty() || !fs::is_directory(root, ec)) return out;
    const fs::path r = fs::path(normal(root));
    for (fs::recursive_directory_iterator it(r, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_directory(ec)) continue;
        const fs::path rel = it->path().lexically_relative(r);
        if (hidden(rel)) { it.disable_recursion_pending(); continue; }
        out.push_back(categoryOf(r, it->path()));
    }
    std::sort(out.begin(), out.end());
    return out;
}

std::string templateFileStem(const std::string& name) {
    std::string s;
    for (unsigned char c : name) {
        if (std::isalnum(c)) s += (char)std::tolower(c);
        else if (c == ' ' || c == '_' || c == '-') { if (!s.empty() && s.back() != '_' && s.back() != '-') s += (c == '-' ? '-' : '_'); }
    }
    while (!s.empty() && (s.back() == '_' || s.back() == '-')) s.pop_back();
    return s.empty() ? std::string("template") : s;
}

std::string uniqueTemplatePath(const std::string& dir, const std::string& name) {
    const std::string stem = templateFileStem(name);
    std::error_code ec;
    fs::path p = fs::path(dir) / (stem + ".plan");
    for (int n = 2; fs::exists(p, ec); ++n) p = fs::path(dir) / (stem + "_" + std::to_string(n) + ".plan");
    return normal(p);
}

Plan extractTemplate(const Plan& src, int level, const std::vector<uint32_t>& ids, const Vec2& origin,
                     const std::string& srcBaseDir, const std::string& dstBaseDir, const std::string& name) {
    Plan t;
    t.name = name;
    t.author = src.author;
    t.scale = src.scale;
    t.grid = src.grid;
    t.materials = src.materials;
    for (Material& m : t.materials) m.texture = rebase(m.texture, srcBaseDir, dstBaseDir);
    Level L;
    if (level >= 0 && level < (int)src.levels.size()) { L.name = src.levels[(size_t)level].name; L.height = src.levels[(size_t)level].height; }
    L.elevation = 0.0;
    if (level < 0 || level >= (int)src.levels.size()) { t.levels.push_back(L); return t; }

    const std::set<uint32_t> want(ids.begin(), ids.end());
    const std::vector<Element>& from = src.levels[(size_t)level].elements;
    std::map<uint32_t, uint32_t> remap;
    // Lines and the rest first (keeping their drawing order), then the openings whose line came along.
    for (const Element& e : from) {
        if (e.kind == Kind::Opening || !want.count(e.id)) continue;
        Element c = e;
        c.id = t.newId();
        remap[e.id] = c.id;
        translateElement(c, Vec2{ -origin.x, -origin.y });
        if (c.kind == Kind::Ref || c.kind == Kind::Image || isMolding(c)) c.ref = rebase(c.ref, srcBaseDir, dstBaseDir);
        if (isMolding(c) && c.host && !want.count(c.host)) {   // its wall stays behind: it keeps the face it ran on
            const MoldingPath mp = moldingPath(src, level, e);
            if (mp.host) {
                c.pts = moldingFaceLine(mp);
                c.closed = mp.closed;
                translateElement(c, Vec2{ -origin.x, -origin.y });
            }
            c.host = 0;
        }
        L.elements.push_back(std::move(c));
    }
    for (Element& c : L.elements)   // moldings that came with their wall: to the wall's new id
        if (isMolding(c) && c.host) c.host = remap.count(c.host) ? remap[c.host] : 0;
    for (const Element& e : from) {
        if (e.kind != Kind::Opening || !remap.count(e.host)) continue;
        Element c = e;
        c.id = t.newId();
        c.host = remap[e.host];
        L.elements.push_back(std::move(c));
    }
    t.levels.push_back(std::move(L));
    return t;
}

int countInstances(const Plan& plan, const std::string& baseDir, const std::string& absTemplate) {
    const std::string target = normal(absTemplate);
    int n = 0;
    for (const Level& l : plan.levels)
        for (const Element& e : l.elements)
            if (e.kind == Kind::Ref && !e.ref.empty() && normal(resolveRefPath(baseDir, e.ref)) == target) ++n;
    return n;
}

} // namespace plans
