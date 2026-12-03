// The game's configuration in the sandboxed "My Documents" (DocsDir), created from the game's
// defaults on first launch with the settings from games/<id>/game.conf. Included into runtime.cpp.
#include <fstream>
#include <sstream>

static std::string ReadText(const std::string& path)
{
	std::ifstream f(path, std::ios::binary);
	std::stringstream ss; ss << f.rdbuf(); return ss.str();
}

// Sets "Key=Value" for every occurrence of Key in an ini file's text.
static void SetIniValue(std::string& text, const std::string& key, const std::string& value)
{
	size_t pos = 0;
	while ((pos = text.find("\n" + key + "=", pos)) != std::string::npos)
	{
		size_t start = pos + 1 + key.size() + 1, end = text.find_first_of("\r\n", start);
		text.replace(start, (end == std::string::npos ? text.size() : end) - start, value);
		pos = start;
	}
}

static std::string FirstExisting(std::initializer_list<std::string> paths)
{
	for (const std::string& p : paths)
		if (access(p.c_str(), F_OK) == 0) return p;
	return {};
}

static void PrepareConfig()
{
	struct Setting { const char* key; const char* value; };
	static const Setting firstRun[] = { GAME_INI_FIRST_RUN { nullptr, nullptr } };
	static const Setting always[] = { GAME_INI_ALWAYS { nullptr, nullptr } };

	std::string dir = DocsDir + GAME_CONFIG_DIR "/";
	for (const char* sub : { "", "Save", "Save/cache" }) mkdir((dir + sub).c_str(), 0755);
	std::string ini = dir + GAME_INI;
	bool seed = access(ini.c_str(), F_OK) != 0;
	std::string text = ReadText(seed ? FirstExisting({ SystemDir + "/" GAME_INI, SystemDir + "/Default.ini" }) : ini);
	if (seed)
	{
		std::string user = FirstExisting({ SystemDir + "/User.ini", SystemDir + "/DefUser.ini" });
		if (!user.empty()) std::ofstream(dir + "User.ini", std::ios::binary) << ReadText(user);
		for (const Setting* s = firstRun; s->key; s++) SetIniValue(text, s->key, s->value);
	}
	for (const Setting* s = always; s->key; s++) SetIniValue(text, s->key, s->value);
	std::ofstream(ini, std::ios::binary) << text;
}
