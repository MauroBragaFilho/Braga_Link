#include "obs_bsp_integration.hpp"

#include <cstring>

#include <obs-frontend-api.h>
#include <obs-module.h>

namespace bdsm_qt {

namespace {

std::string current_scene_name()
{
	obs_source_t *src = obs_frontend_preview_program_mode_active() ? obs_frontend_get_current_preview_scene()
								       : obs_frontend_get_current_scene();
	std::string name;
	if (src) {
		if (const char *n = obs_source_get_name(src))
			name = n;
		obs_source_release(src);
	}
	return name;
}

struct ScanCtx {
	ObsBspScan *scan;
};

bool enum_sources_cb(void *param, obs_source_t *src)
{
	auto *ctx = static_cast<ScanCtx *>(param);
	const char *name = obs_source_get_name(src);
	if (!name)
		return true;
	ctx->scan->taken_names.insert(name);
	const char *id = obs_source_get_unversioned_id(src);
	if (id && std::strcmp(id, bdsm::bsp::kBspSourceId) == 0) {
		bdsm::bsp::ObsBspSourceInfo info;
		info.name = name;
		if (obs_data_t *st = obs_source_get_settings(src)) { // precisa de release
			if (const char *d = obs_data_get_string(st, bdsm::bsp::kSettingDevice))
				info.device_name = d;
			const char *manual = obs_data_get_string(st, bdsm::bsp::kSettingManual);
			const char *last = obs_data_get_string(st, bdsm::bsp::kSettingLastHost);
			bdsm::Endpoint ep;
			if (manual && *manual && bdsm::bsp::parse_bsp_endpoint(manual, ep))
				info.host = ep.host;
			else if (last)
				info.host = last;
			obs_data_release(st);
		}
		ctx->scan->sources.push_back(std::move(info));
	}
	return true;
}

bool enum_scenes_cb(void *param, obs_source_t *scene_src)
{
	auto *ctx = static_cast<ScanCtx *>(param);
	const char *sname = obs_source_get_name(scene_src);
	if (!sname)
		return true;
	ctx->scan->taken_names.insert(sname);
	obs_scene_t *scene = obs_scene_from_source(scene_src); // emprestado
	if (!scene)
		return true;
	for (auto &info : ctx->scan->sources)
		if (obs_scene_find_source_recursive(scene, info.name.c_str())) // item emprestado
			info.scenes.push_back(sname);
	return true;
}

} // namespace

ObsBspScan scan_bsp()
{
	ObsBspScan scan;
	scan.target_scene = current_scene_name();
	ScanCtx ctx{&scan};
	obs_enum_sources(enum_sources_cb, &ctx);
	obs_enum_scenes(enum_scenes_cb, &ctx);
	return scan;
}

BspAddOutcome add_bsp_source_for(const std::string &device_name, const std::string &host, const std::string &link_key)
{
	BspAddOutcome out;
	ObsBspScan scan = scan_bsp();
	out.target_scene = scan.target_scene;
	bdsm::bsp::BspAddPlan plan =
		bdsm::bsp::plan_add_bsp_source(device_name, host, scan.target_scene, scan.sources, scan.taken_names);
	out.action = plan.action;
	out.source_name = plan.source_name;
	if (plan.action == bdsm::bsp::BspAddAction::AlreadyInScene) {
		out.ok = true; // nada a fazer: nao duplica
		return out;
	}

	obs_source_t *scene_src = obs_frontend_preview_program_mode_active() ? obs_frontend_get_current_preview_scene()
									     : obs_frontend_get_current_scene();
	obs_scene_t *scene = scene_src ? obs_scene_from_source(scene_src) : nullptr; // emprestado de scene_src
	if (!scene) {
		if (scene_src)
			obs_source_release(scene_src);
		out.error_key = "BdsmLink.Err.NoScene";
		return out;
	}

	obs_source_t *src = nullptr;
	if (plan.action == bdsm::bsp::BspAddAction::AddExisting) {
		src = obs_get_source_by_name(plan.source_name.c_str()); // referencia nova
	} else { // CreateNew
		obs_data_t *settings = obs_data_create();
		const std::string device = device_name.empty() ? std::string() : "BDSM (" + device_name + ")";
		obs_data_set_string(settings, bdsm::bsp::kSettingDevice, device.c_str());
		obs_data_set_string(settings, bdsm::bsp::kSettingLastHost, host.c_str());
		if (!link_key.empty()) { // so vale enquanto `device` for este (ver read_config)
			obs_data_set_string(settings, bdsm::bsp::kSettingLinkKey, link_key.c_str());
			obs_data_set_string(settings, bdsm::bsp::kSettingLinkDevice, device.c_str());
		}
		src = obs_source_create(bdsm::bsp::kBspSourceId, plan.source_name.c_str(), settings, nullptr);
		obs_data_release(settings);
	}
	if (!src) {
		obs_source_release(scene_src);
		out.error_key = "BdsmLink.Err.BspCreateFailed";
		return out;
	}
	// A cena guarda a propria referencia ao item/fonte; a nossa e liberada em seguida.
	obs_sceneitem_t *item = obs_scene_add(scene, src); // item emprestado (sem release)
	obs_source_release(src);
	obs_source_release(scene_src);
	if (!item) {
		out.error_key = "BdsmLink.Err.BspCreateFailed";
		return out;
	}
	out.ok = true;
	return out;
}

} // namespace bdsm_qt
