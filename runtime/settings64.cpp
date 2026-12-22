// user.settings before the game starts (Documents\The Witcher 3\user.settings, an ini file):
//  - [Localization] TextLanguage / SpeechLanguage: a language whose files are installed. A GOG install can carry a
//    single text language (e.g. only ru.w3strings); the game's default (EN) then shows "#PANEL_..." keys.
//    The device language wins when its files are there, then English, then the first one found.
//  - [Viewport] Resolution = the screen, so the back buffer matches the surface (no letterbox).
#include <dirent.h>
#include <sys/stat.h>

#include <algorithm>
#include <set>
#include <map>
#include <string>
#include <vector>

#include "rt64.h"
#include "wsi64.h"

namespace rt
{
namespace
{
std::string lower(std::string s) { for (auto& ch : s) ch = (char)tolower((unsigned char)ch); return s; }

// language codes of <dir>/*<suffix> ("ru.w3strings" -> "ru", "rupc.w3speech" -> "ru"): lower case -> as written on disk.
// The game keys its languages by the file names, case-sensitively (its string hash and compare): user.settings must
// name them exactly so ("ru", not "RU": with "RU" no strings load and the menus show #PANEL_... keys)
std::map<std::string, std::string> languages(const std::string& dir, const std::string& suffix)
{
	std::map<std::string, std::string> out;
	if (DIR* d = opendir(dir.c_str()))
	{
		while (dirent* e = readdir(d))
		{
			std::string name = e->d_name, n = lower(name);
			if (n.size() > suffix.size() && n.compare(n.size() - suffix.size(), suffix.size(), suffix) == 0)
				out[n.substr(0, n.size() - suffix.size())] = name.substr(0, n.size() - suffix.size());
		}
		closedir(d);
	}
	return out;
}

std::string pick(const std::map<std::string, std::string>& have, const std::string& current, const std::string& prefer)
{
	if (have.empty()) return current;
	if (!current.empty() && have.count(lower(current))) return have.at(lower(current));   // the player's choice, still installed
	if (!prefer.empty() && have.count(prefer)) return have.at(prefer);
	if (have.count("en")) return have.at("en");
	return have.begin()->second;
}

struct Ini
{
	struct Section { std::string name; std::vector<std::string> lines; };
	std::vector<Section> sections;   // sections[0]: lines before the first [section]
	bool utf16 = false;              // the file is UTF-16 LE (as the game may write it): kept so
	size_t rawSize = 0;

	void load(const std::string& path)
	{
		sections.assign(1, Section{});
		FILE* f = fopen(path.c_str(), "rb");
		if (!f) return;
		std::string text;
		char buf[4096];
		size_t n;
		while ((n = fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
		fclose(f);
		rawSize = text.size();
		// UTF-16 LE (BOM FF FE, or zero high bytes): to 8 bits (the file is ASCII text)
		if ((text.size() >= 2 && (uint8_t)text[0] == 0xff && (uint8_t)text[1] == 0xfe) || (text.size() >= 2 && text[1] == 0 && text[0] != 0))
		{
			utf16 = true;
			size_t st = (uint8_t)text[0] == 0xff ? 2 : 0;
			std::string t8;
			for (size_t k = st; k + 1 < text.size(); k += 2) t8 += text[k + 1] ? '?' : text[k];
			text = t8;
		}
		size_t i = 0;
		while (i < text.size())
		{
			size_t j = text.find('\n', i);
			if (j == std::string::npos) j = text.size();
			std::string line = text.substr(i, j - i);
			if (!line.empty() && line.back() == '\r') line.pop_back();
			if (line.size() > 1 && line[0] == '[' && line.back() == ']') sections.push_back({line.substr(1, line.size() - 2), {}});
			else sections.back().lines.push_back(line);
			i = j + 1;
		}
	}
	Section& section(const std::string& name)
	{
		for (auto& s : sections) if (lower(s.name) == lower(name)) return s;
		sections.push_back({name, {}});
		return sections.back();
	}
	std::string get(const std::string& sec, const std::string& key)
	{
		for (auto& l : section(sec).lines)
		{
			size_t k = l.find('=');
			if (k != std::string::npos && lower(l.substr(0, k)) == lower(key)) return l.substr(k + 1);
		}
		return "";
	}
	// every section of that name (a file can repeat one; which the game reads is not known)
	void set(const std::string& sec, const std::string& key, const std::string& value)
	{
		section(sec);
		for (auto& s2 : sections) if (&s2 != &sections[0] && lower(s2.name) == lower(sec)) setIn(s2, key, value);
	}
	void setIn(Section& s, const std::string& key, const std::string& value)
	{
		for (auto& l : s.lines)
		{
			size_t k = l.find('=');
			if (k != std::string::npos && lower(l.substr(0, k)) == lower(key)) { l = key + "=" + value; return; }
		}
		// before trailing blank lines
		auto it = s.lines.end();
		while (it != s.lines.begin() && (it - 1)->empty()) --it;
		s.lines.insert(it, key + "=" + value);
	}
	void save(const std::string& path)
	{
		std::string out;
		for (size_t i = 0; i < sections.size(); i++)
		{
			if (i) out += "[" + sections[i].name + "]\r\n";
			for (auto& l : sections[i].lines) out += l + "\r\n";
		}
		if (utf16)
		{
			std::string w = "\xff\xfe";
			for (char ch : out) { w += ch; w += '\0'; }
			out = w;
		}
		FILE* f = fopen(path.c_str(), "wb");
		if (!f) { log("user.settings: cannot write %s", path.c_str()); return; }
		fwrite(out.data(), 1, out.size(), f);
		fclose(f);
	}
};
}

// The launcher's graphics presets, resolved from bin/config/r4game/user_config_matrix/pc/rendering.xml (the game's
// own low / medium presets: the real keys behind its Virtual_* options) and postprocess.xml. "Minimum" is the low
// preset with the post-processing (antialiasing, bloom, vignette) off too. The GPU limits the frame rate on phones.
struct KV { const char* sec; const char* key; const char* value; };
static const KV qMinimum[] = {
	{"Foliage", "MaxVisibilityDepth", "4"},
	{"Gameplay/EntityPool", "SpawnedLimit", "75"},
	{"LevelOfDetail", "DecalsHideDistance", "15"},
	{"Rendering", "AtlasTextureDownscale", "2"},
	{"Rendering", "CascadeShadowFadeTreshold", "2.0"},
	{"Rendering", "CascadeShadowQuality", "0"},
	{"Rendering", "CascadeShadowmapSize", "1024"},
	{"Rendering", "DetailTextureDownscale", "2"},
	{"Rendering", "GlobalOceanTesselationFactor", "8"},
	{"Rendering", "GrassDensity", "1400.0"},
	{"Rendering", "HairWorksAALevel", "0"},
	{"Rendering", "HairWorksLevel", "0"},
	{"Rendering", "MaxAtlasTextureSize", "2048"},
	{"Rendering", "MaxCascadeCount", "3"},
	{"Rendering", "MaxCubeShadowSize", "256"},
	{"Rendering", "MaxSpotShadowSize", "256"},
	{"Rendering", "MaxTerrainShadowAtlasCount", "2"},
	{"Rendering", "MaxTextureAnizotropy", "1"},
	{"Rendering", "MaxTextureSize", "1024"},
	{"Rendering", "TerrainErrorMetricMultiplier", "30"},
	{"Rendering", "TerrainScreenSpaceErrorThreshold", "4.0"},
	{"Rendering", "TerrainScreenSpaceErrorThresholdFar", "8.0"},
	{"Rendering", "TextureDownscale", "2"},
	{"Rendering", "TextureMemoryBudget", "200"},
	{"Rendering", "UseDynamicWaterSimulation", "false"},
	{"Rendering/SpeedTree", "FoliageDistanceScale", "0.8"},
	{"Rendering/SpeedTree", "FoliageShadowDistanceScale", "8.0"},
	{"Rendering/SpeedTree", "GrassDistanceScale", "0.5"},
	{"PostProcess", "AllowMotionBlur", "false"},
	{"PostProcess", "AllowBlur", "false"},
	{"PostProcess", "AllowDOF", "false"},
	{"PostProcess", "AllowChromaticAberration", "false"},
	{"PostProcess", "AllowShafts", "false"},
	{"PostProcess", "SSAOSolution", "0"},
	{"PostProcess", "SharpenAmount", "0"},
	{"PostProcess", "AllowAntialias", "false"},
	{"PostProcess", "AllowBloom", "false"},
	{"PostProcess", "AllowVignette", "false"},
	{nullptr, nullptr, nullptr}
};
static const KV qLow[] = {
	{"Foliage", "MaxVisibilityDepth", "4"},
	{"Gameplay/EntityPool", "SpawnedLimit", "75"},
	{"LevelOfDetail", "DecalsHideDistance", "15"},
	{"Rendering", "AtlasTextureDownscale", "2"},
	{"Rendering", "CascadeShadowFadeTreshold", "2.0"},
	{"Rendering", "CascadeShadowQuality", "0"},
	{"Rendering", "CascadeShadowmapSize", "1024"},
	{"Rendering", "DetailTextureDownscale", "2"},
	{"Rendering", "GlobalOceanTesselationFactor", "8"},
	{"Rendering", "GrassDensity", "1400.0"},
	{"Rendering", "HairWorksAALevel", "0"},
	{"Rendering", "HairWorksLevel", "0"},
	{"Rendering", "MaxAtlasTextureSize", "2048"},
	{"Rendering", "MaxCascadeCount", "3"},
	{"Rendering", "MaxCubeShadowSize", "256"},
	{"Rendering", "MaxSpotShadowSize", "256"},
	{"Rendering", "MaxTerrainShadowAtlasCount", "2"},
	{"Rendering", "MaxTextureAnizotropy", "1"},
	{"Rendering", "MaxTextureSize", "1024"},
	{"Rendering", "TerrainErrorMetricMultiplier", "30"},
	{"Rendering", "TerrainScreenSpaceErrorThreshold", "4.0"},
	{"Rendering", "TerrainScreenSpaceErrorThresholdFar", "8.0"},
	{"Rendering", "TextureDownscale", "2"},
	{"Rendering", "TextureMemoryBudget", "200"},
	{"Rendering", "UseDynamicWaterSimulation", "false"},
	{"Rendering/SpeedTree", "FoliageDistanceScale", "0.8"},
	{"Rendering/SpeedTree", "FoliageShadowDistanceScale", "8.0"},
	{"Rendering/SpeedTree", "GrassDistanceScale", "0.5"},
	{"PostProcess", "AllowMotionBlur", "false"},
	{"PostProcess", "AllowBlur", "false"},
	{"PostProcess", "AllowDOF", "false"},
	{"PostProcess", "AllowChromaticAberration", "false"},
	{"PostProcess", "AllowShafts", "false"},
	{"PostProcess", "SSAOSolution", "0"},
	{"PostProcess", "SharpenAmount", "0"},
	{"PostProcess", "AllowAntialias", "true"},
	{"PostProcess", "AllowBloom", "true"},
	{nullptr, nullptr, nullptr}
};
static const KV qMedium[] = {
	{"Foliage", "MaxVisibilityDepth", "8"},
	{"Gameplay/EntityPool", "SpawnedLimit", "100"},
	{"LevelOfDetail", "DecalsHideDistance", "30"},
	{"Rendering", "AtlasTextureDownscale", "1"},
	{"Rendering", "CascadeShadowFadeTreshold", "1.5"},
	{"Rendering", "CascadeShadowQuality", "0"},
	{"Rendering", "CascadeShadowmapSize", "1024"},
	{"Rendering", "DetailTextureDownscale", "1"},
	{"Rendering", "GlobalOceanTesselationFactor", "16"},
	{"Rendering", "GrassDensity", "1600.0"},
	{"Rendering", "HairWorksAALevel", "0"},
	{"Rendering", "HairWorksLevel", "0"},
	{"Rendering", "MaxAtlasTextureSize", "2048"},
	{"Rendering", "MaxCascadeCount", "4"},
	{"Rendering", "MaxCubeShadowSize", "512"},
	{"Rendering", "MaxSpotShadowSize", "512"},
	{"Rendering", "MaxTerrainShadowAtlasCount", "3"},
	{"Rendering", "MaxTextureAnizotropy", "4"},
	{"Rendering", "MaxTextureSize", "2048"},
	{"Rendering", "TerrainErrorMetricMultiplier", "20"},
	{"Rendering", "TerrainScreenSpaceErrorThreshold", "3.0"},
	{"Rendering", "TerrainScreenSpaceErrorThresholdFar", "7.0"},
	{"Rendering", "TextureDownscale", "1"},
	{"Rendering", "TextureMemoryBudget", "300"},
	{"Rendering", "UseDynamicWaterSimulation", "false"},
	{"Rendering/SpeedTree", "FoliageDistanceScale", "1.0"},
	{"Rendering/SpeedTree", "FoliageShadowDistanceScale", "12.0"},
	{"Rendering/SpeedTree", "GrassDistanceScale", "0.8"},
	{"PostProcess", "AllowMotionBlur", "false"},
	{"PostProcess", "AllowBlur", "true"},
	{"PostProcess", "AllowDOF", "true"},
	{"PostProcess", "AllowChromaticAberration", "false"},
	{"PostProcess", "AllowShafts", "true"},
	{"PostProcess", "SSAOSolution", "1"},
	{"PostProcess", "SharpenAmount", "1"},
	{"PostProcess", "AllowAntialias", "true"},
	{"PostProcess", "AllowBloom", "true"},
	{nullptr, nullptr, nullptr}
};

// "Mobile": the minimum preset and below what the game's menu offers (bin/config/base/rendering.ini keys the menu does
// not show): two shadow cascades of 512, smaller cube/spot shadows, shorter mesh and foliage distances, lower LODs
// in gameplay, fewer decals, no temporal antialiasing. Only the picture changes: pop-in and blockier shadows.
static const KV qMobileExtra[] = {
	{"Rendering", "CascadeShadowmapSize", "512"},
	{"Rendering", "MaxCascadeCount", "2"},
	{"Rendering", "MaxTerrainShadowAtlasCount", "1"},
	{"Rendering", "MaxCubeShadowSize", "128"},
	{"Rendering", "MaxSpotShadowSize", "128"},
	{"Rendering", "CascadeShadowFadeTreshold", "2.0"},
	{"Rendering", "MeshRenderingDistanceScale", "0.7"},
	{"Rendering", "MeshLODDistanceScale", "0.6"},
	{"Rendering", "EnableTemporalAA", "false"},
	{"Rendering", "DynamicDecalsLimit", "20"},
	{"Rendering", "DynamicDecalsChunkLimit", "10"},
	{"Rendering", "DecalsChance", "0.5"},
	{"Rendering", "TerrainScreenSpaceErrorThreshold", "6.0"},
	{"Rendering", "TerrainScreenSpaceErrorThresholdFar", "12.0"},
	{"Rendering", "GrassDensity", "800.0"},
	{"Rendering", "GlobalOceanTesselationFactor", "4"},
	{"Rendering/SpeedTree", "FoliageDistanceScale", "0.6"},
	{"Rendering/SpeedTree", "GrassDistanceScale", "0.4"},
	{"Rendering/SpeedTree", "FoliageShadowDistanceScale", "4.0"},
	{"LevelOfDetail", "MeshLodGameplayDownscale", "1"},
	{"LevelOfDetail", "CharacterLodGameplayDownscale", "1"},
	{"LevelOfDetail", "DecalsHideDistance", "10"},
	{"Budget", "DecalBudget", "40"},
	{"PostProcess", "AllowSoftLight", "false"},
	{nullptr, nullptr, nullptr}
};

void prepareUserSettings()
{
	std::string docs = hostPath("C:\\Users\\Geralt\\Documents\\The Witcher 3");
	for (size_t i = 1; i <= docs.size(); i++) if (i == docs.size() || docs[i] == '/') mkdir(docs.substr(0, i).c_str(), 0755);
	std::string path = hostPath("C:\\Users\\Geralt\\Documents\\The Witcher 3\\user.settings");
	if (path.compare(0, docs.size(), docs) != 0)
	{
		// the settings files are kept in the app's internal storage (hostPath): a copy in Documents that is newer
		// (edited by hand, or from before) comes in
		mkdir(path.substr(0, path.rfind('/')).c_str(), 0755);
		for (const char* n : {"user.settings", "input.settings"})
		{
			std::string from = docs + "/" + n, to = path.substr(0, path.rfind('/') + 1) + n;
			struct stat a, b;
			if (stat(from.c_str(), &a) != 0 || (stat(to.c_str(), &b) == 0 && b.st_mtime >= a.st_mtime)) continue;
			FILE* in = fopen(from.c_str(), "rb");
			FILE* out = in ? fopen(to.c_str(), "wb") : nullptr;
			char buf[65536]; size_t k;
			if (out) while ((k = fread(buf, 1, sizeof buf, in)) > 0) fwrite(buf, 1, k, out);
			if (out) fclose(out);
			if (in) fclose(in);
			log("%s: taken from Documents into the app's storage (%s)", n, to.c_str());
		}
	}
	Ini ini;
	ini.load(path);

	std::string content0 = hostPath("C:\\Witcher3\\content\\content0");
	auto text = languages(content0, ".w3strings");
	auto speech = languages(content0, "pc.w3speech");
	std::string loc = lower(config.locale.substr(0, 2));
	std::string t = pick(text, ini.get("Localization", "TextLanguage"), loc);
	if (!config.textLang.empty() && text.count(lower(config.textLang))) t = text.at(lower(config.textLang));
	// speech in the text language when it is installed (a Russian install: RU text and RU voices)
	std::string s = speech.count(lower(t)) ? speech.at(lower(t)) : pick(speech, ini.get("Localization", "SpeechLanguage"), lower(t));
	if (!config.speechLang.empty() && speech.count(lower(config.speechLang))) s = speech.at(lower(config.speechLang));
	// the game starts with the Requested* languages and writes TextLanguage/SpeechLanguage from them
	if (!t.empty()) { ini.set("Localization", "TextLanguage", t); ini.set("Localization", "RequestedTextLanguage", t); config.gameLang = lower(t); }
	// user.settings alone does not choose the language here (the game left its variables empty and took EN); its
	// command line does: "-lang XX -speech XX" (upper case, as the game lists the languages it found)
	{
		auto up = [](std::string x) { for (auto& ch : x) ch = (char)toupper((unsigned char)ch); return x; };
		if (!t.empty()) config.gameArgs += "-lang " + up(t);
		if (!s.empty()) config.gameArgs += std::string(config.gameArgs.empty() ? "" : " ") + "-speech " + up(s);
	}
	if (!s.empty()) { ini.set("Localization", "SpeechLanguage", s); ini.set("Localization", "RequestedSpeechLanguage", s); }

	int w, h;
	wsi::displaySize(w, h);
	if (config.renderW > 0 && config.renderH > 0) { w = config.renderW & ~1; h = config.renderH & ~1; }
	else if (config.renderScale > 0 && config.renderScale < 100) { w = w * config.renderScale / 100 & ~1; h = h * config.renderScale / 100 & ~1; }
	if (config.worldScale > 0 && config.worldScale < 100) { config.worldW = w * config.worldScale / 100 & ~7; config.worldH = h * config.worldScale / 100 & ~7; }
	// quoted, as the game writes it: unquoted "2800x1260" reads as 2800
	ini.set("Viewport", "Resolution", "\"" + std::to_string(w) + "x" + std::to_string(h) + "\"");
	// the game drops the whole file when its [General] ConfigVersion differs from bin/config/base/general.ini's
	// (then every setting, the language too, is back to the defaults)
	{
		Ini base;
		base.load(hostPath("C:\\Witcher3\\bin\\config\\base\\general.ini"));
		std::string v = base.get("General", "ConfigVersion");
		if (!v.empty() && ini.get("General", "ConfigVersion") != v) { ini.set("General", "ConfigVersion", v); log("user.settings: ConfigVersion %s", v.c_str()); }
	}
	if (ini.get("Viewport", "FullScreenMode").empty()) ini.set("Viewport", "FullScreenMode", "2");
	// the game's own frame limit (menu: frame rate limit, [Engine] LimitFPS) waits by spinning on the clock: with
	// 30 the main thread spent 60% of its time in that loop (f_1400f06d0) on a fast core, heat that the GPU's clock
	// then pays for. With the launcher's FRAME LIMIT the frames are timed by it instead (a sleep): the game's is off.
	if (config.fpsLimit > 0)
	{
		std::string was = ini.get("Engine", "LimitFPS");
		if (was != "0") { ini.set("Engine", "LimitFPS", "0"); log("user.settings: the game's frame limit (%s) off, the launcher's FRAME LIMIT times the frames", was.empty() ? "default" : was.c_str()); }
	}
	if (const char* e = getenv("W3_QUALITY")) config.quality = atoi(e);
	if (config.quality >= 1 && config.quality <= 4)
	{
		const KV* q = config.quality == 1 || config.quality == 4 ? qMinimum : config.quality == 2 ? qLow : qMedium;
		for (; q->sec; q++) ini.set(q->sec, q->key, q->value);
		if (config.quality == 4) for (q = qMobileExtra; q->sec; q++) ini.set(q->sec, q->key, q->value);
		static const char* names[] = {"", "minimum", "low", "medium", "mobile"};
		log("user.settings: graphics preset %s", names[config.quality]);
	}
	ini.save(path);

	std::string have;
	for (auto& l : text) have += l.second + " ";
	have += "/ speech: ";
	for (auto& l : speech) have += l.second + " ";
	{
		std::string loc;
		for (auto& l : ini.section("Localization").lines) if (!l.empty()) loc += l + "; ";
		log("user.settings: %zu bytes%s, %zu sections, [Localization] %s", ini.rawSize, ini.utf16 ? " UTF-16" : "", ini.sections.size() - 1, loc.c_str());
		int nl = 0;
		for (auto& s2 : ini.sections) if (lower(s2.name) == "localization") nl++;
		if (nl > 1) log("user.settings: %d [Localization] sections", nl);
	}
	log("command line: %s", config.gameArgs.c_str());
	log("user.settings: text %s, speech %s (installed text: %s), resolution %dx%d", t.c_str(), s.c_str(), have.c_str(), w, h);
}
}
