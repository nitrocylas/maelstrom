#include "I18N.hpp"
#include <wx/string.h>
#include <string>
#include <wx/translation.h>
#include <wx/strconv.h>

#include "libslic3r_version.h"

#include <algorithm>
#include <array>

namespace Slic3r { namespace GUI { 

namespace {

// "Orca" in front of one of these is the name of something else: their cloud, their test models, their tools.
const std::array<wxString, 11>& kept_names()
{
	static const std::array<wxString, 11> names{"Cloud", "Cube", "Tolerance", "String", "YOLO", "Preset", "Palette", "Badge",
	                                            "Slicer", "Plugin", "Flow"};
	return names;
}

bool is_kept_name(const wxString& word)
{
	const auto& names = kept_names();
	return std::find(names.begin(), names.end(), word) != names.end();
}

wxString word_before(const wxString& text, size_t pos)
{
	const size_t end = text.find_last_not_of(" ", pos == 0 ? 0 : pos - 1);
	if (pos == 0 || end == wxString::npos)
		return {};
	const size_t space = text.find_last_of(" \n", end);
	const size_t begin = space == wxString::npos ? 0 : space + 1;
	return text.substr(begin, end + 1 - begin);
}

wxString word_after(const wxString& text, size_t pos)
{
	if (pos >= text.length() || text[pos] != ' ')
		return {};
	size_t end = pos + 1;
	while (end < text.length() && wxIsalpha(text[end]))
		++end;
	return text.substr(pos + 1, end - pos - 1);
}

} // namespace

wxString I18N::branded(const wxString& text)
{
	static const wxString ORCA = "Orca";
	if (text.find(ORCA) == wxString::npos)
		return text;

	wxString out = text;
	out.Replace("OrcaSlicer", SLIC3R_APP_NAME);
	out.Replace("Orca Slicer", SLIC3R_APP_NAME);

	const wxString name = SLIC3R_APP_NAME;
	for (size_t pos = out.find(ORCA); pos != wxString::npos; pos = out.find(ORCA, pos)) {
		const size_t end        = pos + ORCA.length();
		const bool   whole_word = (pos == 0 || !wxIsalnum(out[pos - 1])) && (end == out.length() || !wxIsalnum(out[end]));
		// The word can also come first in a translation, as in "Cube Orca"
		if (!whole_word || is_kept_name(word_after(out, end)) || is_kept_name(word_before(out, pos))) {
			pos = end;
			continue;
		}
		out.replace(pos, ORCA.length(), name);
		pos += name.length();
	}
	return out;
}

wxString L_str(const std::string &str)
{
	//! Explicitly specify that the source string is already in UTF-8 encoding
	return wxGetTranslation(wxString(str.c_str(), wxConvUTF8));
}

} }
