#include "bsp_source.hpp"

#include <algorithm>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <string>

#include <QCoreApplication>
#include <QMetaObject>
#include <QThread>

#include <obs-module.h>
#include <util/platform.h>

#include "bsp_manager.hpp"
#include "bsp_stream_session.hpp"

namespace bdsm_qt {

namespace {

using bdsm::bsp::LatencyPreset;

constexpr const char *kId = "bdsm_bsp_source";

// ---------------------------------------------------------------------------------------------
// Destino dos quadros: guarda o obs_source_t* sob um mutex. A thread de midia so chega ao OBS por
// aqui; detach() (chamado ANTES de a fonte ser destruida) espera qualquer chamada em andamento e
// impede as proximas, entao o ponteiro nunca fica pendente.
class BspSink : public IBspSink {
public:
	explicit BspSink(obs_source_t *src) : source_(src) {}

	void detach()
	{
		std::lock_guard<std::mutex> l(mu_);
		source_ = nullptr;
	}

	void on_video(const VideoFrameView &v) override
	{
		std::lock_guard<std::mutex> l(mu_);
		if (!source_ || v.fmt == PixFmt::None)
			return;
		obs_source_frame2 f = {};
		video_format fmt = v.fmt == PixFmt::NV12 ? VIDEO_FORMAT_NV12
				   : v.fmt == PixFmt::I444 ? VIDEO_FORMAT_I444
							   : VIDEO_FORMAT_I420;
		for (int i = 0; i < 4; ++i) {
			f.data[i] = const_cast<uint8_t *>(v.data[i]); // o OBS copia o quadro em output_video2
			f.linesize[i] = (uint32_t)std::max(0, v.linesize[i]);
		}
		f.width = (uint32_t)v.width;
		f.height = (uint32_t)v.height;
		f.timestamp = os_gettime_ns(); // o jitter buffer ja decidiu o instante: "agora"
		f.format = fmt;
		f.range = v.full_range ? VIDEO_RANGE_FULL : VIDEO_RANGE_PARTIAL;
		f.flip = false;
		f.flags = 0;
		f.trc = VIDEO_TRC_DEFAULT;
		if (!video_format_get_parameters_for_format(v.bt709 ? VIDEO_CS_709 : VIDEO_CS_601, f.range, fmt,
							    f.color_matrix, f.color_range_min, f.color_range_max))
			return;
		obs_source_output_video2(source_, &f);
	}

	void on_audio(const AudioFrameView &a) override
	{
		std::lock_guard<std::mutex> l(mu_);
		if (!source_ || a.frames <= 0 || a.sample_rate <= 0)
			return;
		speaker_layout sp;
		switch (a.channels) {
		case 1:
			sp = SPEAKERS_MONO;
			break;
		case 2:
			sp = SPEAKERS_STEREO;
			break;
		case 3:
			sp = SPEAKERS_2POINT1;
			break;
		case 4:
			sp = SPEAKERS_4POINT0;
			break;
		case 5:
			sp = SPEAKERS_4POINT1;
			break;
		case 6:
			sp = SPEAKERS_5POINT1;
			break;
		case 8:
			sp = SPEAKERS_7POINT1;
			break;
		default:
			return;
		}
		obs_source_audio out = {};
		for (int c = 0; c < a.channels && c < MAX_AV_PLANES; ++c)
			out.data[c] = (const uint8_t *)a.planes[c];
		out.frames = (uint32_t)a.frames;
		out.speakers = sp;
		out.format = AUDIO_FORMAT_FLOAT_PLANAR;
		out.samples_per_sec = (uint32_t)a.sample_rate;
		// linha do tempo CONTINUA (amostra a amostra), reancorada se se afastar > 100 ms do relogio
		uint64_t now = os_gettime_ns();
		int64_t diff = (int64_t)(now - audio_ts_);
		if (audio_ts_ == 0 || std::llabs(diff) > 100000000LL)
			audio_ts_ = now;
		out.timestamp = audio_ts_;
		audio_ts_ += (uint64_t)a.frames * 1000000000ULL / (uint64_t)a.sample_rate;
		obs_source_output_audio(source_, &out);
	}

	void on_no_signal() override
	{
		std::lock_guard<std::mutex> l(mu_);
		if (source_)
			obs_source_output_video2(source_, nullptr); // desativa a textura: a fonte fica vazia ("sem sinal")
		audio_ts_ = 0;
	}

	BspSession *session = nullptr; // so a thread da UI mexe

private:
	std::mutex mu_;
	obs_source_t *source_;
	uint64_t audio_ts_ = 0;
};

BspConfig read_config(obs_data_t *s)
{
	BspConfig c;
	if (const char *d = obs_data_get_string(s, bdsm::bsp::kSettingDevice))
		c.device_name = d;
	if (const char *m = obs_data_get_string(s, bdsm::bsp::kSettingManual))
		c.manual = m;
	if (const char *h = obs_data_get_string(s, bdsm::bsp::kSettingLastHost))
		c.last_host = h;
	// a chave do Link so vale para o celular para o qual o dock a gravou (o usuario pode trocar `device`)
	const char *lk = obs_data_get_string(s, bdsm::bsp::kSettingLinkKey);
	const char *ld = obs_data_get_string(s, bdsm::bsp::kSettingLinkDevice);
	if (lk && *lk && ld && c.device_name == ld)
		c.link_key = lk;
	c.preset = (int)obs_data_get_int(s, bdsm::bsp::kSettingLatency);
	if (c.preset < 0 || c.preset > 2)
		c.preset = 1;
	return c;
}

bool on_ui_thread()
{
	QCoreApplication *app = QCoreApplication::instance();
	return app && QThread::currentThread() == app->thread();
}

// ---------------------------------------------------------------------------------------------
struct BspSource {
	obs_source_t *source = nullptr;
	std::shared_ptr<BspSink> sink;
};

void create_session_on_ui(const std::shared_ptr<BspSink> &sink, const BspConfig &cfg)
{
	BspManager *m = BspManager::instance();
	if (!m || m->isShutdown() || sink->session)
		return;
	sink->session = m->createSession(sink.get(), cfg);
}

void destroy_session_on_ui(const std::shared_ptr<BspSink> &sink)
{
	BspManager *m = BspManager::instance();
	BspSession *s = sink->session;
	sink->session = nullptr;
	if (!s)
		return;
	if (m)
		m->destroySession(s); // sincrono: junta a thread de midia
	else {
		s->shutdown();
		delete s;
	}
}

// Executa `fn` na thread da UI: direto se ja estiver nela, senao enfileirado (nunca bloqueia).
template<class F> void run_on_ui(F fn)
{
	if (on_ui_thread()) {
		fn();
		return;
	}
	BspManager *m = BspManager::instance();
	QObject *ctx = m ? static_cast<QObject *>(m) : static_cast<QObject *>(QCoreApplication::instance());
	if (ctx)
		QMetaObject::invokeMethod(ctx, std::move(fn), Qt::QueuedConnection);
}

const char *get_name(void *) { return obs_module_text("BspSource.Name"); }

void get_defaults(obs_data_t *s)
{
	obs_data_set_default_string(s, bdsm::bsp::kSettingDevice, "");
	obs_data_set_default_string(s, bdsm::bsp::kSettingManual, "");
	obs_data_set_default_string(s, bdsm::bsp::kSettingLastHost, "");
	obs_data_set_default_int(s, bdsm::bsp::kSettingLatency, 1);
}

void *create(obs_data_t *settings, obs_source_t *source)
{
	auto *s = new BspSource();
	s->source = source;
	s->sink = std::make_shared<BspSink>(source);
	BspConfig cfg = read_config(settings);
	auto sink = s->sink;
	run_on_ui([sink, cfg] { create_session_on_ui(sink, cfg); });
	return s;
}

void destroy(void *data)
{
	auto *s = static_cast<BspSource *>(data);
	if (!s)
		return;
	s->sink->detach(); // espera chamadas em andamento; depois disso a thread de midia nao toca mais no OBS
	auto sink = s->sink;
	if (on_ui_thread()) {
		destroy_session_on_ui(sink); // junta a thread de midia aqui mesmo
	} else {
		run_on_ui([sink] { destroy_session_on_ui(sink); }); // o BspManager::shutdown() cobre o encerramento do OBS
	}
	delete s;
}

void update(void *data, obs_data_t *settings)
{
	auto *s = static_cast<BspSource *>(data);
	if (!s)
		return;
	BspConfig cfg = read_config(settings);
	auto sink = s->sink;
	run_on_ui([sink, cfg] {
		if (sink->session)
			sink->session->applyConfig(cfg);
		else
			create_session_on_ui(sink, cfg);
	});
}

bool on_reconnect(obs_properties_t *, obs_property_t *, void *data)
{
	auto *s = static_cast<BspSource *>(data);
	if (s && s->sink->session)
		s->sink->session->reconnect();
	return true; // atualiza o painel (a propriedade de estado)
}

obs_properties_t *get_properties(void *data)
{
	auto *s = static_cast<BspSource *>(data);
	obs_properties_t *props = obs_properties_create();

	BspManager *m = BspManager::instance();
	if (m)
		m->browser()->kick(); // procura de novo enquanto o painel esta aberto

	obs_property_t *list = obs_properties_add_list(props, bdsm::bsp::kSettingDevice,
						       obs_module_text("BspSource.Device"), OBS_COMBO_TYPE_LIST,
						       OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(list, obs_module_text("BspSource.DeviceNone"), "");
	std::string current;
	if (s && s->source) {
		if (obs_data_t *st = obs_source_get_settings(s->source)) {
			if (const char *d = obs_data_get_string(st, bdsm::bsp::kSettingDevice))
				current = d;
			obs_data_release(st);
		}
	}
	bool found_current = current.empty();
	if (m) {
		for (const auto &ep : m->browser()->endpoints()) {
			obs_property_list_add_string(list, ep.name.c_str(), ep.name.c_str());
			if (ep.name == current)
				found_current = true;
		}
	}
	if (!found_current) {
		std::string label = current + " " + obs_module_text("BspSource.DeviceNotFound");
		obs_property_list_add_string(list, label.c_str(), current.c_str());
	}

	obs_properties_add_text(props, bdsm::bsp::kSettingManual, obs_module_text("BspSource.Manual"), OBS_TEXT_DEFAULT);

	obs_property_t *lat = obs_properties_add_list(props, bdsm::bsp::kSettingLatency,
						      obs_module_text("BspSource.Latency"), OBS_COMBO_TYPE_LIST,
						      OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(lat, obs_module_text("BspSource.Latency.Low"), 0);
	obs_property_list_add_int(lat, obs_module_text("BspSource.Latency.Balanced"), 1);
	obs_property_list_add_int(lat, obs_module_text("BspSource.Latency.Stable"), 2);

	obs_properties_add_button2(props, "reconnect", obs_module_text("BspSource.Reconnect"), on_reconnect, s);

	QString status = s && s->sink->session ? s->sink->session->statusText() : bsp_text("BspSource.State.Idle");
	obs_property_t *info = obs_properties_add_text(props, "status", status.toUtf8().constData(), OBS_TEXT_INFO);
	obs_property_text_set_info_type(info, OBS_TEXT_INFO_NORMAL);
	return props;
}

} // namespace

void register_bsp_source()
{
	static obs_source_info info = {};
	info.id = kId;
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_ASYNC_VIDEO | OBS_SOURCE_AUDIO | OBS_SOURCE_DO_NOT_DUPLICATE;
	info.icon_type = OBS_ICON_TYPE_CAMERA;
	info.get_name = get_name;
	info.create = create;
	info.destroy = destroy;
	info.update = update;
	info.get_defaults = get_defaults;
	info.get_properties = get_properties;
	obs_register_source(&info);
}

} // namespace bdsm_qt
