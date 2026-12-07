#include "tally.hpp"

#include <set>
#include <utility>

#include "bsp_link.hpp" // normalize_device_name

namespace bdsm {
namespace {

bool is_ascii_space(unsigned char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f'; }

// Decodifica um ponto de codigo UTF-8 em s[i]; devolve o comprimento (>=1). Invalido -> 1 byte.
size_t decode_cp(const std::string &s, size_t i, unsigned &cp)
{
	unsigned char c = (unsigned char)s[i];
	size_t n = 1;
	if (c < 0x80) {
		cp = c;
		return 1;
	} else if ((c & 0xE0) == 0xC0) {
		n = 2;
		cp = c & 0x1F;
	} else if ((c & 0xF0) == 0xE0) {
		n = 3;
		cp = c & 0x0F;
	} else if ((c & 0xF8) == 0xF0) {
		n = 4;
		cp = c & 0x07;
	} else {
		cp = 0xFFFD;
		return 1;
	}
	if (i + n > s.size()) {
		cp = 0xFFFD;
		return 1;
	}
	for (size_t k = 1; k < n; ++k) {
		unsigned char cc = (unsigned char)s[i + k];
		if ((cc & 0xC0) != 0x80) {
			cp = 0xFFFD;
			return 1;
		}
		cp = (cp << 6) | (cc & 0x3F);
	}
	return n;
}

void append_cp(std::string &o, unsigned cp)
{
	if (cp < 0x80) {
		o += (char)cp;
	} else if (cp < 0x800) {
		o += (char)(0xC0 | (cp >> 6));
		o += (char)(0x80 | (cp & 0x3F));
	} else if (cp < 0x10000) {
		o += (char)(0xE0 | (cp >> 12));
		o += (char)(0x80 | ((cp >> 6) & 0x3F));
		o += (char)(0x80 | (cp & 0x3F));
	} else {
		o += (char)(0xF0 | (cp >> 18));
		o += (char)(0x80 | ((cp >> 12) & 0x3F));
		o += (char)(0x80 | ((cp >> 6) & 0x3F));
		o += (char)(0x80 | (cp & 0x3F));
	}
}

unsigned fold_cp(unsigned cp)
{
	if (cp >= 'A' && cp <= 'Z')
		return cp + 32;
	if (cp >= 0xC0 && cp <= 0xDE && cp != 0xD7)
		return cp + 32;
	if ((cp >= 0x100 && cp <= 0x137) || (cp >= 0x14A && cp <= 0x177))
		return (cp % 2 == 0) ? cp + 1 : cp;
	return cp;
}

} // namespace

std::string norm(const std::string &s)
{
	std::string out;
	bool pending_space = false;
	size_t i = 0;
	while (i < s.size()) {
		unsigned cp;
		size_t n = decode_cp(s, i, cp);
		i += n;
		bool space = (cp < 0x80 && is_ascii_space((unsigned char)cp)) || cp == 0xA0;
		if (space) {
			pending_space = !out.empty();
			continue;
		}
		if (pending_space) {
			out += ' ';
			pending_space = false;
		}
		append_cp(out, fold_cp(cp));
	}
	return out; // espacos finais nunca sao emitidos (pending_space so vira ' ' antes de outro caractere)
}

std::optional<std::string> expected_ndi_name(const std::optional<std::string> &ndi_stream_name)
{
	if (!ndi_stream_name || ndi_stream_name->empty())
		return std::nullopt;
	return "BDSM (" + *ndi_stream_name + ")";
}

namespace {

struct Reach {
	std::set<std::string> ndi;         // nomes NDI normalizados
	std::set<std::string> names;       // nomes de fonte normalizados
	std::vector<BspTallySettings> bsp; // settings das fontes BSP visiveis

	void merge(const Reach &o)
	{
		ndi.insert(o.ndi.begin(), o.ndi.end());
		names.insert(o.names.begin(), o.names.end());
		bsp.insert(bsp.end(), o.bsp.begin(), o.bsp.end());
	}
};

void walk(SceneGraph &g, const std::string &scene, int depth, std::set<std::string> &visited, Reach &r)
{
	if (visited.count(scene) || depth > 16) // protege contra ciclos
		return;
	visited.insert(scene);
	for (const std::string &src : g.scene_sources(scene)) {
		r.names.insert(norm(src));
		if (g.is_scene(src)) {
			walk(g, src, depth + 1, visited, r);
			continue;
		}
		if (auto n = g.ndi_name_of(src)) {
			if (!n->empty())
				r.ndi.insert(norm(*n));
			continue; // fonte NDI: nao e BSP
		}
		if (auto b = g.bsp_settings_of(src))
			r.bsp.push_back(std::move(*b));
	}
}

Reach collect(SceneGraph &g, const std::optional<std::string> &scene)
{
	Reach r;
	if (!scene)
		return r;
	std::set<std::string> visited;
	walk(g, *scene, 0, visited, r);
	return r;
}

bool ends_with(const std::string &s, const std::string &suf)
{
	return s.size() >= suf.size() && s.compare(s.size() - suf.size(), suf.size(), suf) == 0;
}

} // namespace

bool ndi_name_matches_stream(const std::string &obs_ndi_name, const std::string &ndi_stream_name)
{
	if (ndi_stream_name.empty())
		return false;
	std::string n = norm(obs_ndi_name);
	if (n == norm("BDSM (" + ndi_stream_name + ")"))
		return true;
	// tolerancia: a parte "MAQUINA" pode diferir; compara o "(sender)" final
	std::string suffix = "(" + norm(ndi_stream_name) + ")";
	return ends_with(n, suffix);
}

namespace {

// O que o casamento automatico do BSP precisa saber de TODOS os celulares da lista.
struct BspCtx {
	std::set<std::string> keys;       // chaves ("host:porta") existentes
	std::map<std::string, int> names; // bspStreamName normalizado -> quantos celulares o anunciam
};

BspCtx bsp_ctx(const std::vector<TallyTarget> &targets)
{
	BspCtx c;
	for (const auto &t : targets) {
		c.keys.insert(t.key);
		if (t.bsp_stream_name) {
			const std::string n = bsp::normalize_device_name(*t.bsp_stream_name);
			if (!n.empty())
				++c.names[n];
		}
	}
	return c;
}

// Regra do cabecalho (tally.hpp): chave valida casa so com o seu celular; sem ela, nome sem ambiguidade.
bool bsp_matches(const TallyTarget &t, const BspTallySettings &s, const BspCtx &c)
{
	// a) chave: so vale enquanto `device` for aquele para o qual foi gravada (como em read_config da fonte)
	//    e se ainda existe um celular com ela na lista
	if (!s.link_key.empty() && s.link_device == s.device && c.keys.count(s.link_key))
		return s.link_key == t.key;
	// b) nome: com o BSP do celular no ar (bspStreamName) e um unico celular com esse nome
	if (!t.bsp_stream_name)
		return false;
	const std::string want = bsp::normalize_device_name(*t.bsp_stream_name);
	if (want.empty() || bsp::normalize_device_name(s.device) != want)
		return false;
	auto it = c.names.find(want);
	return it != c.names.end() && it->second == 1;
}

bool matches(const TallyTarget &t, const Reach &r, const BspCtx &c)
{
	if (!t.mapping.empty())
		return r.names.count(norm(t.mapping)) > 0;
	if (t.ndi_stream_name && !t.ndi_stream_name->empty())
		for (const auto &n : r.ndi)
			if (ndi_name_matches_stream(n, *t.ndi_stream_name))
				return true;
	for (const auto &s : r.bsp)
		if (bsp_matches(t, s, c))
			return true;
	return false;
}

} // namespace

std::map<std::string, std::string> compute_tally(SceneGraph &graph, const std::vector<TallyTarget> &targets)
{
	Reach prog = collect(graph, graph.program_scene());
	Reach prev = collect(graph, graph.preview_scene());
	if (graph.transition_active()) {
		auto from = graph.transition_from_scene();
		if (from && graph.is_scene(*from)) {
			// `prog` (destino) ainda nao esta totalmente no ar: vira PREVIEW; a origem segue PROGRAM.
			Reach incoming = std::move(prog);
			prog = collect(graph, from);
			prev.merge(incoming);
		}
	}
	const BspCtx ctx = bsp_ctx(targets);
	std::map<std::string, std::string> out;
	for (const auto &t : targets) {
		if (matches(t, prog, ctx))
			out[t.key] = "PROGRAM";
		else if (matches(t, prev, ctx))
			out[t.key] = "PREVIEW";
		else
			out[t.key] = "OFF";
	}
	return out;
}

bool BatteryAlert::update(int level)
{
	if (!alerted_ && level < low_) {
		alerted_ = true;
		return true;
	}
	if (alerted_ && level >= rearm_)
		alerted_ = false;
	return false;
}

} // namespace bdsm
