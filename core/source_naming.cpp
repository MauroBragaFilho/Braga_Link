#include "source_naming.hpp"

namespace bdsm {

std::string friendly_source_name(const std::string &device_name)
{
	std::string clean;
	for (unsigned char c : device_name)
		if (c >= 0x20 && c != 0x7F) // descarta controles (bytes UTF-8 >= 0x80 passam)
			clean += (char)c;
	// apara espacos nas pontas
	size_t b = clean.find_first_not_of(' ');
	size_t e = clean.find_last_not_of(' ');
	clean = (b == std::string::npos) ? std::string() : clean.substr(b, e - b + 1);
	if (clean.empty())
		clean = "Celular";
	// limita a 64 bytes sem cortar no meio de um caractere UTF-8
	if (clean.size() > 64) {
		size_t cut = 64;
		while (cut > 0 && ((unsigned char)clean[cut] & 0xC0) == 0x80)
			--cut;
		clean.resize(cut);
	}
	return "BDSM - " + clean;
}

std::string unique_source_name(const std::string &base, const std::set<std::string> &taken)
{
	if (!taken.count(base))
		return base;
	for (int i = 2; i < 10000; ++i) {
		std::string cand = base + " (" + std::to_string(i) + ")";
		if (!taken.count(cand))
			return cand;
	}
	return base + " (x)"; // inalcancavel na pratica
}

} // namespace bdsm
