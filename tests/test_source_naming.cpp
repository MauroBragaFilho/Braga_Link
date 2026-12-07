// Nomes de fonte neutros (core/source_naming), usados pelo BSP e pelo NDI.
#include "bsp_link.hpp"
#include "minitest.hpp"
#include "source_naming.hpp"

using namespace bdsm;

TEST(friendly_name_basic_and_sanitized)
{
	CHECK_EQ(friendly_source_name("Galaxy A51"), "BDSM - Galaxy A51");
	CHECK_EQ(friendly_source_name("  Galaxy A51 \t\n"), "BDSM - Galaxy A51");
	CHECK_EQ(friendly_source_name(""), "BDSM - Celular");
	CHECK_EQ(friendly_source_name("   "), "BDSM - Celular");
	CHECK_EQ(friendly_source_name("C\xC3\xA2mera \xC3\xA7"), "BDSM - C\xC3\xA2mera \xC3\xA7"); // UTF-8 preservado
}

TEST(friendly_name_truncates_without_splitting_utf8)
{
	std::string longName(70, 'x');
	CHECK_EQ(friendly_source_name(longName).size(), (size_t)(7 + 64));
	std::string u; // 40 x "ã" = 80 bytes; o corte em 64 cai no limite de um caractere
	for (int i = 0; i < 40; ++i)
		u += "\xC3\xA3";
	CHECK_EQ(friendly_source_name(u).size(), (size_t)(7 + 64));
	std::string odd = "a"; // 81 bytes: o byte 64 e o 2o byte de um "ã" -> recua um caractere
	odd += u;
	std::string g = friendly_source_name(odd).substr(7);
	CHECK(g.size() <= 64);
	CHECK_EQ(g.size(), (size_t)63);
	CHECK_EQ((unsigned char)g[g.size() - 1], 0xA3u);
	CHECK_EQ((unsigned char)g[g.size() - 2], 0xC3u); // termina num par completo (sem metade solta)
}

TEST(unique_name_suffixes)
{
	CHECK_EQ(unique_source_name("BDSM - A", {}), "BDSM - A");
	CHECK_EQ(unique_source_name("BDSM - A", {"BDSM - A"}), "BDSM - A (2)");
	CHECK_EQ(unique_source_name("BDSM - A", {"BDSM - A", "BDSM - A (2)"}), "BDSM - A (3)");
	CHECK_EQ(unique_source_name("BSP - A", {"BDSM - A"}), "BSP - A"); // comparacao exata
}

// O nome da fonte BSP usa a mesma sanitizacao, so troca o prefixo (sem depender do NDI).
TEST(friendly_bsp_name_reuses_neutral_sanitizer)
{
	CHECK_EQ(bsp::friendly_bsp_source_name("  Galaxy A51 \t"), "BSP - Galaxy A51");
	CHECK_EQ(bsp::friendly_bsp_source_name(""), "BSP - Celular");
	std::string longName(70, 'x');
	CHECK_EQ(bsp::friendly_bsp_source_name(longName), "BSP - " + friendly_source_name(longName).substr(7));
}
