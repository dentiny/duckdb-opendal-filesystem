#include "opendal_file_system.hpp"
#include "opendal_path.hpp"

#include "duckdb/common/exception.hpp"
#include "duckdb/common/string_util.hpp"
#include "duckdb/common/unordered_set.hpp"
#include "duckdb/function/scalar/string_common.hpp"

#include <algorithm>
#include <cctype>
#include <string_view>
#include <utility>

namespace duckdb {
namespace {

// Decode an entire run of escaped bytes together so UTF-8 characters stay intact.
// Escaped glob metacharacters are literal bytes in the object name.
string DecodeGlobPattern(const string &pattern) {
	string result;
	for (idx_t i = 0; i < pattern.size();) {
		const auto start = i;
		while (i + 2 < pattern.size() && pattern[i] == '%' &&
		       std::isxdigit(static_cast<unsigned char>(pattern[i + 1])) &&
		       std::isxdigit(static_cast<unsigned char>(pattern[i + 2]))) {
			i += 3;
		}
		if (i == start) {
			result += pattern[i++];
			continue;
		}
		for (const auto ch : StringUtil::URLDecode(pattern.substr(start, i - start))) {
			if (std::string_view("*?[]\\").find(ch) != std::string_view::npos) {
				result += '\\';
			}
			result += ch;
		}
	}
	return result;
}

void AddPosition(vector<idx_t> &positions, idx_t pos) {
	if (std::find(positions.begin(), positions.end(), pos) == positions.end()) {
		positions.push_back(pos);
	}
}

struct GlobDirectory {
	string prefix;
	// A recursive wildcard can match zero or more directories. Keep all possible
	// pattern positions together so each directory needs only one listing.
	vector<idx_t> positions;
};

vector<OpenFileInfo> ExpandGlob(opendal::Operator &op, const string &uri_prefix, const string &prefix,
                                const string &pattern) {
	const bool directories_only = pattern.back() == '/';
	const auto parts = StringUtil::Split(pattern, '/');
	vector<GlobDirectory> pending {{prefix, {0}}};
	unordered_set<string> matches;
	while (!pending.empty()) {
		auto current = std::move(pending.back());
		pending.pop_back();
		// Visit appended positions too: each adjacent ** can match zero directories.
		for (idx_t i = 0; i < current.positions.size(); ++i) {
			const auto pos = current.positions[i];
			if (parts[pos] == "**" && pos + 1 < parts.size()) {
				AddPosition(current.positions, pos + 1);
			}
		}
		auto lister = op.GetLister(current.prefix);
		while (auto entry = lister.Next()) {
			const auto &key = entry->path;
			if (key.size() <= current.prefix.size() || !StringUtil::StartsWith(key, current.prefix)) {
				continue;
			}
			const bool directory = key.back() == '/';
			const auto name =
			    key.substr(current.prefix.size(), key.size() - current.prefix.size() - (directory ? 1 : 0));
			if (name.empty() || name == "." || name == ".." || name.find('/') != string::npos) {
				continue;
			}
			vector<idx_t> next;
			for (auto pos : current.positions) {
				const auto &part = parts[pos];
				const bool recursive = part == "**";
				if (!recursive && !duckdb::Glob(name.data(), name.size(), part.data(), part.size())) {
					continue;
				}
				const bool last = pos + 1 == parts.size();
				if (last && directory == directories_only) {
					matches.insert(uri_prefix + StringUtil::URLEncode(key.substr(prefix.size()), false));
				}
				if (directory && (recursive || !last)) {
					AddPosition(next, recursive ? pos : pos + 1);
				}
			}
			if (!next.empty()) {
				pending.push_back({key, std::move(next)});
			}
		}
	}
	vector<OpenFileInfo> result(matches.begin(), matches.end());
	std::sort(result.begin(), result.end());
	return result;
}

} // namespace

vector<OpenFileInfo> OpenDALFileSystem::Glob(const string &path_p, FileOpener *opener_p) {
	const auto wildcard = path_p.find_first_of("*?[");
	if (wildcard == string::npos) {
		return {OpenFileInfo(path_p)};
	}
	OpenDALPath path;
	if (!OpenDALPath::TryParse(path_p, path)) {
		throw InvalidInputException("Unsupported OpenDAL path prefix: %s", path_p);
	}
	if (path.scheme == "http") {
		// Query parameters are not glob syntax.
		if (path_p.substr(0, path_p.find('?')).find_first_of("*[") == string::npos) {
			return {OpenFileInfo(path_p)};
		}
		throw InvalidInputException("Globs for HTTP OpenDAL files are not supported");
	}
	const auto uri_prefix = path_p.substr(0, path_p.rfind('/', wildcard) + 1);
	const auto suffix = path_p.substr(uri_prefix.size());
	OpenDALPath prefix;
	if (!OpenDALPath::TryParse(uri_prefix, prefix) || prefix.uri_config != path.uri_config ||
	    prefix.path + StringUtil::URLDecode(suffix) != path.path) {
		throw InvalidInputException("Globs are only supported in OpenDAL object paths");
	}
	auto op = CreateOperator(path_p, path, opener_p);
	return ExpandGlob(*op, uri_prefix, prefix.path, DecodeGlobPattern(suffix));
}

} // namespace duckdb
