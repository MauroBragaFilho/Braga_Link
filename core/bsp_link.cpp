#include "bsp_link.hpp"

#include <algorithm>
#include <cctype>

#include "bsp_proto.hpp"
#include "source_naming.hpp" // friendly_source_name, unique_source_name

namespace bdsm::bsp {

namespace {

std::string lower_ascii(std::string s)
{
	for (char &c : s)
		if (c >= 'A' && c <= 'Z')
			c = (char)(c + 32);
	return s;
}

bool is_ipv4(const std::string &s)
{
	int dots = 0, digits = 0;
	for (char c : s) {
		if (c == '.') {
			if (!digits)
				return false;
			++dots;
			digits = 0;
		} else if (c >= '0' && c <= '9') {
			if (++digits > 3)
				return false;
		} else {
			return false;
		}
	}
	return dots == 3 && digits > 0;
}

int to_int(const std::string &s, int def)
{
	if (s.empty() || s.size() > 6)
		return def;
	int v = 0;
	for (char c : s) {
		if (c < '0' || c > '9')
			return def;
		v = v * 10 + (c - '0');
	}
	return v;
}

} // namespace

bool bsp_endpoint_from_instance(const ServiceInstance &si, BspEndpoint &out)
{
	if (si.port <= 0 || si.port > 65535)
		return false;
	std::string host;
	for (const auto &a : si.addresses)
		if (is_ipv4(a)) {
			host = a;
			break;
		}
	if (host.empty())
		return false;
	BspEndpoint e;
	e.name = si.label();
	e.host = host;
	e.port = si.port;
	auto get = [&](const char *k) {
		auto it = si.txt.find(k);
		return it == si.txt.end() ? std::string() : it->second;
	};
	e.id = get("id").substr(0, 64);
	e.link_port = to_int(get("link"), 0);
	if (e.link_port < 0 || e.link_port > 65535)
		e.link_port = 0;
	e.state = get("st").substr(0, 8);
	e.res = get("res").substr(0, 24);
	e.auth_link = get("auth") == "link";
	e.version = to_int(get("v"), 0);
	std::string n = get("name");
	if (e.name.empty())
		e.name = n.empty() ? host : n;
	out = e;
	return true;
}

std::vector<BspEndpoint> bsp_endpoints_from(const std::vector<ServiceInstance> &instances)
{
	std::vector<BspEndpoint> out;
	for (const auto &si : instances) {
		// so instancias do servico _bsp._tcp (o nome termina com o servico)
		std::string n = lower_ascii(si.name);
		const std::string suffix = std::string(".") + kBspServiceName;
		if (n.size() < suffix.size() || n.compare(n.size() - suffix.size(), suffix.size(), suffix) != 0)
			continue;
		BspEndpoint e;
		if (bsp_endpoint_from_instance(si, e))
			out.push_back(e);
	}
	std::sort(out.begin(), out.end(), [](const BspEndpoint &a, const BspEndpoint &b) { return a.name < b.name; });
	return out;
}

bool parse_bsp_endpoint(const std::string &text, Endpoint &out)
{
	std::string s = text;
	size_t b = s.find_first_not_of(" \t\r\n");
	if (b == std::string::npos)
		return false;
	s = s.substr(b, s.find_last_not_of(" \t\r\n") - b + 1);
	std::string rest = s;
	size_t scheme = rest.find("://");
	if (scheme != std::string::npos && scheme <= 6)
		rest = rest.substr(scheme + 3);
	size_t slash = rest.find('/');
	if (slash != std::string::npos)
		rest = rest.substr(0, slash);
	if (rest.find(':') == std::string::npos)
		s = rest + ":" + std::to_string(kDefaultControlPort);
	else
		s = rest;
	Endpoint e;
	if (!parse_endpoint(s, e) || e.host.empty())
		return false;
	out = e;
	return true;
}

namespace {

// "X (2)" -> "X": sufixo de conflito de nome do mDNS (1 a 3 digitos entre parenteses, no fim).
std::string strip_conflict_suffix(const std::string &s)
{
	if (s.size() < 4 || s.back() != ')')
		return s;
	size_t open = s.rfind('(');
	if (open == std::string::npos || open == 0 || s[open - 1] != ' ')
		return s;
	size_t digits = s.size() - 1 - (open + 1);
	if (digits < 1 || digits > 3)
		return s;
	for (size_t i = open + 1; i + 1 < s.size(); ++i)
		if (s[i] < '0' || s[i] > '9')
			return s;
	return s.substr(0, open - 1);
}

std::string trim_ascii(const std::string &s)
{
	size_t b = 0, e = s.size();
	while (b < e && (s[b] == ' ' || s[b] == '\t'))
		++b;
	while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t'))
		--e;
	return s.substr(b, e - b);
}

} // namespace

std::string normalize_device_name(const std::string &name)
{
	std::string s = trim_ascii(name);
	// tira "BDSM (" ... ")", inclusive com o sufixo de conflito do mDNS depois dele ("BDSM (X) (2)")
	std::string l = lower_ascii(s);
	if (l.rfind("bdsm (", 0) == 0) {
		std::string t = strip_conflict_suffix(s);
		if (!t.empty() && t.back() == ')')
			s = t;
	}
	l = lower_ascii(s);
	if (l.rfind("bdsm (", 0) == 0 && !s.empty() && s.back() == ')')
		s = s.substr(6, s.size() - 7);
	std::string out;
	bool space = true;
	for (unsigned char c : s) {
		if (c < 0x20 || c == 0x7F)
			continue;
		if (c == ' ' || c == '\t') {
			if (!space)
				out += ' ';
			space = true;
		} else {
			out += (char)((c >= 'A' && c <= 'Z') ? c + 32 : c);
			space = false;
		}
	}
	while (!out.empty() && out.back() == ' ')
		out.pop_back();
	return out;
}

int match_device_name(const std::string &want, const std::vector<std::string> &names, MakerPrefix maker,
		      const std::vector<std::string> &hosts, const std::string &preferred_host)
{
	const std::string w = normalize_device_name(want);
	if (w.empty())
		return -1;
	auto host_of = [&](size_t i) { return i < hosts.size() ? hosts[i] : std::string(); };
	// 1) igual
	std::vector<size_t> same;
	for (size_t i = 0; i < names.size(); ++i)
		if (normalize_device_name(names[i]) == w)
			same.push_back(i);
	if (same.size() == 1)
		return (int)same[0];
	if (same.size() > 1) {
		if (!preferred_host.empty())
			for (size_t i : same)
				if (host_of(i) == preferred_host)
					return (int)i;
		const std::string raw = lower_ascii(trim_ascii(want));
		for (size_t i : same)
			if (lower_ascii(trim_ascii(names[i])) == raw)
				return (int)i;
		return -1; // ambiguo: melhor nao achar do que abrir a camera de outro celular
	}
	// 2) <fabricante conhecido> + " " + o outro nome; so com candidato unico
	static const char *const kMakers[] = {
		"samsung", "motorola", "xiaomi", "redmi", "poco", "google", "oneplus", "oppo", "realme", "vivo",
		"iqoo", "huawei", "honor", "sony", "lge", "lg", "asus", "nokia", "hmd", "zte", "nubia", "tcl",
		"alcatel", "lenovo", "nothing", "fairphone", "tecno", "infinix", "itel", "positivo", "multilaser",
		"meizu", "sharp", "kyocera", "htc", "blackview", "ulefone", "doogee", "umidigi", "oukitel", "cubot",
		"unihertz", "blu", "wiko", "cat"};
	auto prefixed = [](const std::string &longer, const std::string &shorter) {
		if (shorter.size() < 2 || longer.size() <= shorter.size() + 1)
			return false;
		size_t cut = longer.size() - shorter.size();
		if (longer.compare(cut, std::string::npos, shorter) != 0 || longer[cut - 1] != ' ')
			return false;
		const std::string maker = longer.substr(0, cut - 1);
		for (const char *m : kMakers)
			if (maker == m)
				return true;
		return false;
	};
	int found = -1;
	for (size_t i = 0; i < names.size(); ++i) {
		const std::string n = normalize_device_name(names[i]);
		if (n.empty())
			continue;
		if (!(maker == MakerPrefix::InWant ? prefixed(w, n) : prefixed(n, w)))
			continue;
		if (found >= 0)
			return -1; // ambiguo
		found = (int)i;
	}
	return found;
}

std::string friendly_bsp_source_name(const std::string &device_name)
{
	// reaproveita a sanitizacao do nome neutro ("BDSM - X", core/source_naming) e troca o prefixo
	std::string f = friendly_source_name(device_name);
	return "BSP - " + f.substr(7);
}

BspAddPlan plan_add_bsp_source(const std::string &device_name, const std::string &host, const std::string &target_scene,
			       const std::vector<ObsBspSourceInfo> &sources, const std::set<std::string> &taken_names)
{
	BspAddPlan plan;
	const std::string want = normalize_device_name(device_name);
	const ObsBspSourceInfo *best = nullptr;
	int best_score = -1;
	for (const auto &s : sources) {
		bool match = false;
		std::string have = normalize_device_name(s.device_name);
		if (!have.empty())
			match = !want.empty() && have == want;
		else
			match = !host.empty() && s.host == host;
		if (!match)
			continue;
		int sc = 0;
		if (std::find(s.scenes.begin(), s.scenes.end(), target_scene) != s.scenes.end())
			sc += 2;
		if (!s.scenes.empty())
			sc += 1;
		if (sc > best_score || (sc == best_score && s.name < best->name)) {
			best = &s;
			best_score = sc;
		}
	}
	if (best) {
		plan.source_name = best->name;
		plan.in_scenes = best->scenes;
		bool in_target = std::find(best->scenes.begin(), best->scenes.end(), target_scene) != best->scenes.end();
		plan.action = in_target ? BspAddAction::AlreadyInScene : BspAddAction::AddExisting;
		return plan;
	}
	plan.action = BspAddAction::CreateNew;
	plan.source_name = unique_source_name(friendly_bsp_source_name(device_name), taken_names);
	return plan;
}

BspIndicator bsp_indicator(bool has_instance, SessionState state)
{
	if (!has_instance || state == SessionState::Idle)
		return BspIndicator::Off;
	return state == SessionState::Receiving ? BspIndicator::Receiving : BspIndicator::Waiting;
}

} // namespace bdsm::bsp
