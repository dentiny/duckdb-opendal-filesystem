#include "catch/catch.hpp"
#include "opendal_file_system.hpp"
#include "opendal_path.hpp"
#include "opendal_remove_utils.hpp"
#include "temporary_directory.hpp"

#include <opendal.hpp>

#include <cstring>
#include <thread>

namespace duckdb {

TEST_CASE("OpenDAL filesystem handles registered prefixes only", "[opendalfs]") {
	OpenDALFileSystem fs;

	REQUIRE(fs.CanSeek());
	REQUIRE(!fs.IsLocalFileSystem());
	REQUIRE(fs.GetName() == "duckdb_opendalfs");
	REQUIRE(fs.PathSeparator("memory://hello.txt") == "/");
	REQUIRE(fs.IsPathAbsolute("memory://hello.txt"));
	REQUIRE(!fs.IsPathAbsolute("hello.txt"));
	REQUIRE(!fs.IsPathAbsolute("unknown://hello.txt"));
	REQUIRE(fs.CanHandleFile("memory://hello.txt"));
	REQUIRE(fs.CanHandleFile("fs://hello.txt"));
	REQUIRE(fs.CanHandleFile("s3://bucket/key"));
	REQUIRE(fs.CanHandleFile("https://example.com/file"));
	REQUIRE(!fs.CanHandleFile("hello.txt"));
	REQUIRE(!fs.CanHandleFile("/tmp/hello.txt"));
	REQUIRE(!fs.CanHandleFile("file:///tmp/hello.txt"));
	REQUIRE(!fs.CanHandleFile("unknown://hello.txt"));
}

TEST_CASE("OpenDAL paths configure every registered storage backend", "[opendalfs]") {
	struct TestCase {
		const char *uri;
		const char *scheme;
		const char *path;
		const char *config_key;
		const char *config_value;
	};
	const TestCase cases[] = {
	    {"memory://file", "memory", "file", "", ""},
	    {"fs://file", "fs", "file", "", ""},
	    {"s3://bucket/file", "s3", "file", "bucket", "bucket"},
	    {"s3a://bucket/file", "s3", "file", "bucket", "bucket"},
	    {"s3n://bucket/file", "s3", "file", "bucket", "bucket"},
	    {"gs://bucket/file", "gcs", "file", "bucket", "bucket"},
	    {"gcs://bucket/file", "gcs", "file", "bucket", "bucket"},
	    {"az://container/file", "azblob", "file", "container", "container"},
	    {"azblob://container/file", "azblob", "file", "container", "container"},
	    {"abfs://account.dfs.core.windows.net/filesystem/file", "azdls", "file", "filesystem", "filesystem"},
	    {"abfss://account.dfs.core.windows.net/filesystem/file", "azdls", "file", "filesystem", "filesystem"},
	    {"azdls://account.dfs.core.windows.net/filesystem/file", "azdls", "file", "filesystem", "filesystem"},
	    {"azfile://account.file.core.windows.net/share/file", "azfile", "file", "share_name", "share"},
	    {"http://example.com/file", "http", "file", "endpoint", "http://example.com"},
	    {"https://example.com/file", "http", "file", "endpoint", "https://example.com"},
	    {"aliyun-drive://resource/file", "aliyun-drive", "file", "drive_type", "resource"},
	    {"b2://bucket/file", "b2", "file", "bucket", "bucket"},
	    {"cos://bucket/file", "cos", "file", "bucket", "bucket"},
	    {"dbfs://workspace.example.com/file", "dbfs", "file", "endpoint", "https://workspace.example.com"},
	    {"dropbox://remote/file", "dropbox", "file", "", ""},
	    {"ftp://ftp.example.com/file", "ftp", "file", "endpoint", "ftp://ftp.example.com"},
	    {"gdrive://service/file", "gdrive", "file", "", ""},
	    {"github://apache/opendal/file", "github", "file", "repo", "opendal"},
	    {"hf://datasets/apache/opendal/file", "hf", "file", "repo_id", "apache/opendal"},
	    {"huggingface://models/apache/opendal/file", "huggingface", "file", "repo_id", "apache/opendal"},
	    {"ipfs://ipfs.io/file", "ipfs", "file", "endpoint", "http://ipfs.io"},
	    {"koofr://api.koofr.net/user/file", "koofr", "file", "email", "user"},
	    {"lakefs://api.example.com/repository/main/file", "lakefs", "file", "repository", "repository"},
	    {"obs://bucket/file", "obs", "file", "bucket", "bucket"},
	    {"onedrive://drive/root/file", "onedrive", "file", "", ""},
	    {"oss://bucket/file", "oss", "file", "bucket", "bucket"},
	    {"pcloud://api.pcloud.com/file", "pcloud", "file", "endpoint", "https://api.pcloud.com"},
	    {"seafile://files.example.com/repository/file", "seafile", "file", "repo_name", "repository"},
	    {"sftp://sftp.example.com/file", "sftp", "file", "endpoint", "sftp.example.com"},
	    {"swift://swift.example.com/container/file", "swift", "file", "container", "container"},
	    {"tos://bucket/file", "tos", "file", "bucket", "bucket"},
	    {"upyun://bucket/file", "upyun", "file", "bucket", "bucket"},
	    {"vercel-artifacts://cache/file", "vercel-artifacts", "cache/file", "", ""},
	    {"vercel-blob://project/file", "vercel-blob", "file", "", ""},
	    {"webdav://dav.example.com/file", "webdav", "file", "endpoint", "https://dav.example.com"},
	    {"yandex-disk://disk/file", "yandex-disk", "file", "", ""},
	};

	for (const auto &test : cases) {
		OpenDALPath path;
		INFO(test.uri);
		REQUIRE(OpenDALPath::TryParse(test.uri, path));
		REQUIRE(path.scheme == test.scheme);
		REQUIRE(path.path == test.path);
		if (*test.config_key) {
			REQUIRE(path.uri_config.at(test.config_key) == test.config_value);
		}
	}
}

TEST_CASE("OpenDAL remove paths are grouped by operator configuration", "[opendalfs]") {
	auto config_provider = [](const string &, const OpenDALPath &path) {
		return path.uri_config;
	};
	auto groups = GroupOpenDALRemovePaths(
	    {"s3://first/a.parquet", "s3://second/b.parquet", "s3://first/c.parquet", "memory://x", "memory://y"},
	    config_provider);

	REQUIRE(groups.size() == 3);
	REQUIRE(groups[0].scheme == "s3");
	REQUIRE(groups[0].config.at("bucket") == "first");
	REQUIRE(groups[0].paths == vector<string> {"a.parquet", "c.parquet"});
	REQUIRE(groups[1].scheme == "s3");
	REQUIRE(groups[1].config.at("bucket") == "second");
	REQUIRE(groups[1].paths == vector<string> {"b.parquet"});
	REQUIRE(groups[2].scheme == "memory");
	REQUIRE(groups[2].config.empty());
	REQUIRE(groups[2].paths == vector<string> {"x", "y"});
}

TEST_CASE("OpenDAL filesystem writes, gets file size, and reads from the memory backend", "[opendalfs][sequential]") {
	OpenDALFileSystem fs;
	auto writer =
	    fs.OpenFile("memory://hello.txt", FileFlags::FILE_FLAGS_WRITE | FileFlags::FILE_FLAGS_FILE_CREATE_NEW);
	REQUIRE(!fs.OnDiskFile(*writer));
	string first = "hello ";
	string second = "world";
	REQUIRE(writer->Write(first.data(), first.size()) == first.size());
	REQUIRE(writer->Write(second.data(), second.size()) == second.size());
	REQUIRE(writer->SeekPosition() == 11);
	REQUIRE(writer->GetFileSize() == 11);
	REQUIRE_THROWS(fs.Truncate(*writer, 5));
	fs.FileSync(*writer);
	writer->Close();
	writer->Close();

	auto op = make_uniq<opendal::Operator>("memory");
	op->Write("hello.txt", "hello world");
	FileMetadata hello_metadata;
	hello_metadata.file_size = 11;
	hello_metadata.file_type = FileType::FILE_TYPE_REGULAR;
	hello_metadata.version_tag = "test-etag";
	OpenDALReadHandle reader(fs, std::move(op), "memory://hello.txt", "hello.txt", FileFlags::FILE_FLAGS_READ,
	                         hello_metadata);
	REQUIRE(reader.Size() == 11);
	REQUIRE(fs.GetVersionTag(reader) == "test-etag");
	REQUIRE(fs.Stats(reader).version_tag == "test-etag");

	char buffer[16] = {};
	REQUIRE(reader.Read(buffer, 5) == 5);
	REQUIRE(string(buffer, 5) == "hello");
	REQUIRE(fs.SeekPosition(reader) == 5);

	std::memset(buffer, 0, sizeof(buffer));
	fs.Seek(reader, 6);
	REQUIRE(reader.Read(buffer, 5) == 5);
	REQUIRE(string(buffer, 5) == "world");
	REQUIRE(fs.SeekPosition(reader) == 11);
	fs.Reset(reader);
	REQUIRE(fs.SeekPosition(reader) == 0);
	std::memset(buffer, 0, sizeof(buffer));
	REQUIRE(reader.Read(buffer, 5) == 5);
	REQUIRE(string(buffer, 5) == "hello");
	reader.Close();
}

TEST_CASE("OpenDAL filesystem supports concurrent positional reads", "[opendalfs]") {
	OpenDALFileSystem fs;
	const string contents = "abcdefghijklmnopqrstuvwxyz";
	auto op = make_uniq<opendal::Operator>("memory");
	op->Write("parallel.txt", contents);
	FileMetadata parallel_metadata;
	parallel_metadata.file_size = static_cast<int64_t>(contents.size());
	parallel_metadata.file_type = FileType::FILE_TYPE_REGULAR;
	OpenDALReadHandle reader(fs, std::move(op), "memory://parallel.txt", "parallel.txt",
	                         FileFlags::FILE_FLAGS_READ | FileFlags::FILE_FLAGS_PARALLEL_ACCESS, parallel_metadata);

	vector<string> results(8, string(3, '\0'));
	vector<idx_t> read_sizes(8);
	vector<std::thread> workers;
	for (idx_t index = 0; index < results.size(); index++) {
		workers.emplace_back([&reader, &results, &read_sizes, index]() {
			read_sizes[index] = reader.Read(results[index].data(), results[index].size(), index * 3);
		});
	}
	for (auto &worker : workers) {
		worker.join();
	}

	for (idx_t index = 0; index < results.size(); index++) {
		REQUIRE(read_sizes[index] == results[index].size());
		REQUIRE(results[index] == contents.substr(index * 3, 3));
	}
	REQUIRE(reader.Tell() == 0);
}

TEST_CASE("OpenDAL exclusive creation preserves existing objects", "[opendalfs]") {
	TemporaryDirectory directory;
	OpenDALFileSystem fs({{"root", directory.Path()}});
	const auto flags =
	    FileFlags::FILE_FLAGS_WRITE | FileFlags::FILE_FLAGS_FILE_CREATE | FileFlags::FILE_FLAGS_EXCLUSIVE_CREATE;
	auto writer = fs.OpenFile("fs://exclusive", flags);
	char value[] = "abc";
	writer->Write(value, 3);
	writer->Close();
	REQUIRE_THROWS(fs.OpenFile("fs://exclusive", flags));
	REQUIRE(fs.OpenFile("fs://exclusive", flags | FileFlags::FILE_FLAGS_NULL_IF_EXISTS) == nullptr);
	auto reader = fs.OpenFile("fs://exclusive", FileFlags::FILE_FLAGS_READ);
	char bytes[3];
	REQUIRE(reader->Read(bytes, 3) == 3);
	REQUIRE(string(bytes, 3) == "abc");
}

TEST_CASE("OpenDAL filesystem rejects invalid paths and closed handles", "[opendalfs]") {
	OpenDALFileSystem fs;
	REQUIRE(fs.OpenFile("memory://missing.txt",
	                    FileFlags::FILE_FLAGS_READ | FileFlags::FILE_FLAGS_NULL_IF_NOT_EXISTS) == nullptr);
	REQUIRE_THROWS(fs.OpenFile("missing.txt", FileFlags::FILE_FLAGS_READ));
	REQUIRE_THROWS(fs.OpenFile("unknown://missing.txt", FileFlags::FILE_FLAGS_READ));
	REQUIRE(!fs.FileExists("missing.txt"));
	REQUIRE(!fs.FileExists("unknown://missing.txt"));

	auto writer =
	    fs.OpenFile("memory://closed.txt", FileFlags::FILE_FLAGS_WRITE | FileFlags::FILE_FLAGS_FILE_CREATE_NEW);
	char unflushed[] = "unflushed";
	writer->Write(unflushed, 9);
	writer->Close();
	char value[] = "x";
	REQUIRE_THROWS(writer->Write(value, 1));
}

TEST_CASE("OpenDAL checks complete path components before recursive removal", "[opendalfs]") {
	for (auto path : {"", "/", " / ", "/tree", ".", "..", "tree/./child", "tree/..", "tree\\child"}) {
		REQUIRE_FALSE(IsSafeRecursiveRemovePath(path));
	}
	REQUIRE_FALSE(IsSafeRecursiveRemovePath(string("a\0b", 3)));
	REQUIRE(IsSafeRecursiveRemovePath("tree/.hidden/a..b/"));
}

TEST_CASE("OpenDAL removes nested files only under the selected directory", "[opendalfs]") {
	TemporaryDirectory directory;
	OpenDALFileSystem fs({{"root", directory.Path()}});
	fs.CreateDirectory("fs://tree/");
	fs.CreateDirectory("fs://tree/nested/");
	for (auto path : {"fs://tree/nested/item", "fs://tree-sibling"}) {
		auto file = fs.OpenFile(path, FileFlags::FILE_FLAGS_WRITE | FileFlags::FILE_FLAGS_FILE_CREATE_NEW);
		file->Close();
	}
	REQUIRE_THROWS(fs.RemoveDirectory("fs://./"));
	REQUIRE_THROWS(fs.RemoveDirectory("fs://tree/../"));
	fs.RemoveDirectory("fs://tree");
	REQUIRE_FALSE(fs.FileExists("fs://tree/nested/item"));
	REQUIRE(fs.FileExists("fs://tree-sibling"));
}

TEST_CASE("OpenDAL filesystem removes objects from the memory backend", "[opendalfs]") {
	OpenDALFileSystem fs;

	REQUIRE_NOTHROW(fs.RemoveFile("memory://removed.txt"));
	REQUIRE(fs.TryRemoveFile("memory://removed.txt"));
	REQUIRE(!fs.TryRemoveFile("removed.txt"));
	REQUIRE(!fs.TryRemoveFile("unknown://removed.txt"));
	REQUIRE(!fs.TryRemoveFile("memory://"));
	REQUIRE_NOTHROW(fs.RemoveFiles({"memory://first.txt", "memory://second.txt"}));
	REQUIRE_THROWS(fs.RemoveFiles({"memory://first.txt", "second.txt"}));
	REQUIRE_THROWS(fs.RemoveFile("removed.txt"));
	REQUIRE_THROWS(fs.RemoveFile("unknown://removed.txt"));
	REQUIRE_THROWS(fs.RemoveFile("memory://"));
}

TEST_CASE("OpenDAL filesystem batch remove deletes grouped objects", "[opendalfs]") {
	TemporaryDirectory directory;
	OpenDALFileSystem fs({{"root", directory.Path()}});

	auto write_file = [&](const string &path, string contents) {
		auto writer = fs.OpenFile(path, FileFlags::FILE_FLAGS_WRITE | FileFlags::FILE_FLAGS_FILE_CREATE_NEW);
		writer->Write(contents.data(), contents.size());
		writer->Close();
	};

	write_file("fs://first.txt", "first");
	write_file("fs://second.txt", "second");
	REQUIRE(fs.FileExists("fs://first.txt"));
	REQUIRE(fs.FileExists("fs://second.txt"));

	fs.RemoveFiles({"fs://first.txt", "fs://second.txt"});

	REQUIRE(!fs.FileExists("fs://first.txt"));
	REQUIRE(!fs.FileExists("fs://second.txt"));
}

TEST_CASE("OpenDAL streams directory entries and propagates callback errors", "[opendalfs]") {
	TemporaryDirectory directory;
	OpenDALFileSystem fs({{"root", directory.Path()}});
	fs.CreateDirectory("fs://parent/");
	fs.CreateDirectory("fs://parent/child/");
	auto file = fs.OpenFile("fs://parent/item", FileFlags::FILE_FLAGS_WRITE | FileFlags::FILE_FLAGS_FILE_CREATE_NEW);
	file->Close();
	unordered_map<string, bool> entries;
	REQUIRE(fs.ListFiles("fs://parent/", [&](const string &path, bool dir) { entries[path] = dir; }));
	REQUIRE(entries.at("parent/child/"));
	REQUIRE_FALSE(entries.at("parent/item"));
	idx_t seen = 0;
	REQUIRE_THROWS(fs.ListFiles("fs://parent/", [&](const string &, bool) {
		++seen;
		throw IOException("stop listing");
	}));
	REQUIRE(seen == 1);
}

TEST_CASE("OpenDAL filesystem creates and lists directories in the memory backend", "[opendalfs]") {
	OpenDALFileSystem fs;

	REQUIRE_NOTHROW(fs.CreateDirectory("memory://directory/"));
	REQUIRE_NOTHROW(fs.CreateDirectory("memory://directory/first/"));
	REQUIRE_NOTHROW(fs.CreateDirectory("memory://directory/second/"));
	idx_t entry_count = 0;
	REQUIRE(fs.ListFiles("memory://directory/", [&](const string &, bool) { entry_count++; }));
	REQUIRE(entry_count == 0);
	REQUIRE(!fs.DirectoryExists("directory/"));
	REQUIRE(!fs.DirectoryExists("unknown://directory/"));
	REQUIRE(!fs.DirectoryExists("memory://"));
	REQUIRE_NOTHROW(fs.RemoveDirectory("memory://directory/first/"));
	REQUIRE_NOTHROW(fs.RemoveDirectory("memory://directory/second/"));
	REQUIRE_NOTHROW(fs.RemoveDirectory("memory://directory/"));
	REQUIRE_THROWS(fs.CreateDirectory("directory/"));
	REQUIRE_THROWS(fs.CreateDirectory("unknown://directory/"));
	REQUIRE_THROWS(fs.CreateDirectory("memory://"));
	REQUIRE_THROWS(fs.ListFiles("directory/", [](const string &, bool) {}));
	REQUIRE_THROWS(fs.ListFiles("unknown://directory/", [](const string &, bool) {}));
	REQUIRE_THROWS(fs.ListFiles("memory://", [](const string &, bool) {}));
	REQUIRE_THROWS(fs.RemoveDirectory("directory/"));
	REQUIRE_THROWS(fs.RemoveDirectory("unknown://directory/"));
	REQUIRE_THROWS(fs.RemoveDirectory("memory://"));
}

TEST_CASE("OpenDAL directory checks distinguish files and missing directories", "[opendalfs]") {
	TemporaryDirectory directory;
	OpenDALFileSystem fs({{"root", directory.Path()}});
	REQUIRE_FALSE(fs.DirectoryExists("fs://missing/"));
	fs.CreateDirectory("fs://empty/");
	REQUIRE(fs.DirectoryExists("fs://empty"));
	REQUIRE(fs.DirectoryExists("fs://empty/"));
	auto file = fs.OpenFile("fs://item", FileFlags::FILE_FLAGS_WRITE | FileFlags::FILE_FLAGS_FILE_CREATE_NEW);
	file->Close();
	REQUIRE_FALSE(fs.DirectoryExists("fs://item"));
	REQUIRE_FALSE(fs.DirectoryExists("memory://missing/"));
}

TEST_CASE("OpenDAL filesystem validates move paths", "[opendalfs]") {
	OpenDALFileSystem fs;

	REQUIRE_THROWS(fs.MoveFile("source.txt", "memory://target.txt"));
	REQUIRE_THROWS(fs.MoveFile("memory://source.txt", "target.txt"));
	REQUIRE_THROWS(fs.MoveFile("memory://", "memory://target.txt"));
	REQUIRE_THROWS(fs.MoveFile("memory://source.txt", "memory://"));
}

TEST_CASE("OpenDAL globs match path components and prune unrelated directories", "[opendalfs]") {
	TemporaryDirectory directory;
	OpenDALFileSystem fs({{"root", directory.Path()}});
	fs.CreateDirectory("fs://data/nested/deep/");
	fs.CreateDirectory("fs://other/");
	for (const auto &path :
	     {"fs://data/a.parquet", "fs://data/b.parquet", "fs://data/a.csv", "fs://data/nested/c.parquet",
	      "fs://data/nested/deep/d.parquet", "fs://data/space name.parquet", "fs://other/unrelated.parquet",
	      "fs://space%20root.parquet", "fs://data/question%3F.txt", "fs://data/questionX.txt",
	      "fs://data/log-%E6%97%A5.txt", "fs://data/star%2A.txt"}) {
		auto writer = fs.OpenFile(path, FileFlags::FILE_FLAGS_WRITE | FileFlags::FILE_FLAGS_FILE_CREATE_NEW);
		writer->Close();
	}
	auto glob = [&](const string &pattern) {
		vector<string> paths;
		for (const auto &match : fs.Glob(pattern)) {
			paths.push_back(match.path);
		}
		return paths;
	};
	REQUIRE(glob("fs://data/*.parquet") ==
	        vector<string> {"fs://data/a.parquet", "fs://data/b.parquet", "fs://data/space%20name.parquet"});
	REQUIRE(glob("fs://data/?.parquet") == vector<string> {"fs://data/a.parquet", "fs://data/b.parquet"});
	REQUIRE(glob("fs://data/[ab].parquet") == vector<string> {"fs://data/a.parquet", "fs://data/b.parquet"});
	REQUIRE(glob("fs://data/*/*.parquet") == vector<string> {"fs://data/nested/c.parquet"});
	REQUIRE(glob("fs://data/**/?.parquet") == vector<string> {"fs://data/a.parquet", "fs://data/b.parquet",
	                                                          "fs://data/nested/c.parquet",
	                                                          "fs://data/nested/deep/d.parquet"});
	REQUIRE(glob("fs://data/**/**/?.parquet") == glob("fs://data/**/?.parquet"));
	REQUIRE(glob("fs://data/*/") == vector<string> {"fs://data/nested/"});
	REQUIRE(glob("fs://data/missing*.parquet").empty());
	REQUIRE(glob("fs://data/a.csv") == vector<string> {"fs://data/a.csv"});
	REQUIRE(glob("fs://other/*.parquet") == vector<string> {"fs://other/unrelated.parquet"});
	REQUIRE(glob("fs://*.parquet") == vector<string> {"fs://space%20root.parquet"});
	REQUIRE(glob("fs://data/question?.txt") == vector<string> {"fs://data/question%3F.txt", "fs://data/questionX.txt"});
	REQUIRE(glob("fs://data/question%3F*.txt") == vector<string> {"fs://data/question%3F.txt"});
	REQUIRE(glob("fs://data/*%E6%97%A5.txt") == vector<string> {"fs://data/log-%E6%97%A5.txt"});
	REQUIRE(glob("fs://data/star%2A*.txt") == vector<string> {"fs://data/star%2A.txt"});
	REQUIRE(glob("fs://data/**/a.parquet") == vector<string> {"fs://data/a.parquet"});
	REQUIRE(glob("fs://data/**/nested/*.parquet") == vector<string> {"fs://data/nested/c.parquet"});
	REQUIRE(glob("fs://data/**/") == vector<string> {"fs://data/nested/", "fs://data/nested/deep/"});
	REQUIRE(glob("fs://data/**/**/**/?.parquet") == glob("fs://data/**/?.parquet"));
	REQUIRE(glob("fs://data/**/*/**/*.parquet") ==
	        vector<string> {"fs://data/nested/c.parquet", "fs://data/nested/deep/d.parquet"});
	REQUIRE(glob("https://example.com/data?token=abc*") == vector<string> {"https://example.com/data?token=abc*"});
	REQUIRE_THROWS(fs.Glob("github://org/*/path/*.csv"));
	REQUIRE_THROWS(fs.Glob("s3://bucket*/data/*.parquet"));
	REQUIRE_THROWS(fs.Glob("https://example.com/*.parquet"));

	auto reader = fs.OpenFile(glob("fs://data/space*.parquet").at(0), FileFlags::FILE_FLAGS_READ);
	REQUIRE(reader->GetFileSize() == 0);
	auto root_reader = fs.OpenFile(glob("fs://*.parquet").at(0), FileFlags::FILE_FLAGS_READ);
	REQUIRE(root_reader->GetFileSize() == 0);
	auto question_reader = fs.OpenFile(glob("fs://data/question?.txt").at(0), FileFlags::FILE_FLAGS_READ);
	REQUIRE(question_reader->GetFileSize() == 0);
}

} // namespace duckdb
