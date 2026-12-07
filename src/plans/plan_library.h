#pragma once
/**
 * @file plan_library.h
 * @brief Template library: plans meant to be placed many times (a pillar, a shop, a house type).
 *
 * A template is an ordinary `.plan` inside the library folder; each subfolder is a category ("pillars",
 * "buildings/shops"…). Placing one adds a Reference to it, so editing the template changes every place it is used.
 * Nothing here knows about pillars or shops: the library is generic, its content is the user's.
 *
 * GL- and ImGui-free (tested by haruka_plan_tests).
 */
#include "plans/plan_model.h"

#include <string>
#include <vector>

namespace plans {

struct TemplateInfo {
    std::string path;       ///< absolute, normalised
    std::string category;   ///< subfolder relative to the library root, '/'-separated; empty = the root itself
    std::string name;       ///< file stem
};

/// Every `.plan` under `root` (recursively), sorted by category then name. Missing root → empty.
std::vector<TemplateInfo> scanTemplates(const std::string& root);

/// The categories (subfolders) under `root`, sorted, including empty ones; the root itself is not listed.
std::vector<std::string> scanCategories(const std::string& root);

/// A file name from a free name: lower case, spaces → '_', only [a-z0-9_-]; never empty.
std::string templateFileStem(const std::string& name);

/// `dir/stem.plan`, or `dir/stem_2.plan`… if taken.
std::string uniqueTemplatePath(const std::string& dir, const std::string& name);

/**
 * @brief A new plan with elements `ids` of `src` level `level`, moved so that `origin` becomes 0,0.
 *
 * Ids are renumbered; an opening comes along when its line does (one whose line stays behind is left out).
 * Paths (references, images, material textures) are rewritten from `srcBaseDir` to `dstBaseDir` so they still point
 * at the same files. The template keeps the source's palette, scale and grid, and one level with the source level's
 * name and height at elevation 0 (a template sits on whatever level it is placed).
 */
Plan extractTemplate(const Plan& src, int level, const std::vector<uint32_t>& ids, const Vec2& origin,
                     const std::string& srcBaseDir, const std::string& dstBaseDir, const std::string& name);

/// How many references in `plan` (any level) point at `absTemplate` (paths relative to `baseDir`).
int countInstances(const Plan& plan, const std::string& baseDir, const std::string& absTemplate);

} // namespace plans
