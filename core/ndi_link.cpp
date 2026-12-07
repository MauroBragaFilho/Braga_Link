#include "ndi_link.hpp"

#include <algorithm>

#include "tally.hpp"

namespace bdsm {

AddPlan plan_add_ndi_source(const std::string &device_name, const std::optional<std::string> &ndi_stream_name,
			    const std::string &target_scene, const std::vector<ObsNdiSourceInfo> &ndi_sources,
			    const std::set<std::string> &taken_names)
{
	AddPlan plan;
	auto expected = expected_ndi_name(ndi_stream_name);
	if (!expected) {
		plan.action = AddAction::NoNdiName;
		return plan;
	}
	plan.ndi_name = *expected;

	const ObsNdiSourceInfo *best = nullptr;
	auto score = [&](const ObsNdiSourceInfo &s) {
		int sc = 0;
		if (norm(s.ndi_name) == norm(*expected))
			sc += 4;
		if (std::find(s.scenes.begin(), s.scenes.end(), target_scene) != s.scenes.end())
			sc += 2;
		if (!s.scenes.empty())
			sc += 1;
		return sc;
	};
	int best_score = -1;
	for (const auto &s : ndi_sources) {
		if (!ndi_name_matches_stream(s.ndi_name, *ndi_stream_name))
			continue;
		int sc = score(s);
		if (sc > best_score || (sc == best_score && s.name < best->name)) {
			best = &s;
			best_score = sc;
		}
	}

	if (best) {
		plan.source_name = best->name;
		plan.in_scenes = best->scenes;
		bool in_target = std::find(best->scenes.begin(), best->scenes.end(), target_scene) != best->scenes.end();
		plan.action = in_target ? AddAction::AlreadyInScene : AddAction::AddExisting;
		return plan;
	}
	plan.action = AddAction::CreateNew;
	plan.source_name = unique_source_name(friendly_source_name(device_name), taken_names);
	return plan;
}

} // namespace bdsm
