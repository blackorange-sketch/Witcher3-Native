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
	void set(const std::string& sec, const std::string& key, const std::string& value)
	{
		auto& s = section(sec);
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
		FILE* f = fopen(path.c_str(), "wb");
		if (!f) { log("user.settings: cannot write %s", path.c_str()); return; }
		for (size_t i = 0; i < sections.size(); i++)
		{
			if (i) fprintf(f, "[%s]\r\n", sections[i].name.c_str());
			for (auto& l : sections[i].lines) fprintf(f, "%s\r\n", l.c_str());
		}
		fclose(f);
	}
};
}

void prepareUserSettings()
{
	std::string docs = hostPath("C:\\Users\\Geralt\\Documents\\The Witcher 3");
	for (size_t i = 1; i <= docs.size(); i++) if (i == docs.size() || docs[i] == '/') mkdir(docs.substr(0, i).c_str(), 0755);
	std::string path = docs + "/user.settings";
	Ini ini;
	ini.load(path);

	std::string content0 = hostPath("C:\\Witcher3\\content\\content0");
	auto text = languages(content0, ".w3strings");
	auto speech = languages(content0, "pc.w3speech");
	std::string loc = lower(config.locale.substr(0, 2));
	std::string t = pick(text, ini.get("Localization", "TextLanguage"), loc);
	// speech in the text language when it is installed (a Russian install: RU text and RU voices)
	std::string s = speech.count(lower(t)) ? speech.at(lower(t)) : pick(speech, ini.get("Localization", "SpeechLanguage"), lower(t));
	// the game starts with the Requested* languages and writes TextLanguage/SpeechLanguage from them
	if (!t.empty()) { ini.set("Localization", "TextLanguage", t); ini.set("Localization", "RequestedTextLanguage", t); config.gameLang = lower(t); }
	if (!s.empty()) { ini.set("Localization", "SpeechLanguage", s); ini.set("Localization", "RequestedSpeechLanguage", s); }

	int w, h;
	wsi::displaySize(w, h);
	ini.set("Viewport", "Resolution", std::to_string(w) + "x" + std::to_string(h));
	if (ini.get("Viewport", "FullScreenMode").empty()) ini.set("Viewport", "FullScreenMode", "2");
	ini.save(path);

	std::string have;
	for (auto& l : text) have += l.second + " ";
	have += "/ speech: ";
	for (auto& l : speech) have += l.second + " ";
	log("user.settings: text %s, speech %s (installed text: %s), resolution %dx%d", t.c_str(), s.c_str(), have.c_str(), w, h);
}
}
