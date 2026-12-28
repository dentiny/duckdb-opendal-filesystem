#pragma once

#include "duckdb/common/file_system.hpp"
#include "duckdb/common/helper.hpp"
#include "duckdb/common/string.hpp"
#include "duckdb/common/typedefs.hpp"
#include "duckdb/common/unordered_map.hpp"
#include "duckdb/common/vector.hpp"
#include "opendal_open_options.hpp"

#include <opendal.hpp>

namespace duckdb {

// Forward declaration.
class OpenDALFileHandle;
struct OpenDALPath;

//! One typed SQL struct covering the fields exposed by the OpenDAL C++ binding.
Value OpenDALStatsValue(const opendal::Metadata &metadata_p);

class OpenDALFileSystem : public FileSystem {
public:
	// TODO(hjiang): revisit config to represent the configuration of the OpenDAL operator.
	explicit OpenDALFileSystem(const unordered_map<string, string> &config_p = {});

public:
	unique_ptr<FileHandle> OpenFile(const string &path_p, FileOpenFlags flags_p,
	                                optional_ptr<FileOpener> opener_p = nullptr) override;
	void Read(FileHandle &handle_p, void *buffer_p, int64_t size_p, idx_t offset_p) override;
	void Write(FileHandle &handle_p, void *buffer_p, int64_t size_p, idx_t offset_p) override;
	int64_t Read(FileHandle &handle_p, void *buffer_p, int64_t size_p) override;
	int64_t Write(FileHandle &handle_p, void *buffer_p, int64_t size_p) override;
	bool Trim(FileHandle &handle_p, idx_t offset_p, idx_t length_p) override;
	int64_t GetFileSize(FileHandle &handle_p) override;
	timestamp_t GetLastModifiedTime(FileHandle &handle_p) override;
	string GetVersionTag(FileHandle &handle_p) override;
	FileType GetFileType(FileHandle &handle_p) override;
	FileMetadata Stats(FileHandle &handle_p) override;
	optional<FileMetadata> GetStatsIfExists(const OpenFileInfo &file_p,
	                                        optional_ptr<FileOpener> opener_p = nullptr) override;
	void FileSync(FileHandle &handle_p) override;
	void Reset(FileHandle &handle_p) override;
	void Seek(FileHandle &handle_p, idx_t location_p) override;
	idx_t SeekPosition(FileHandle &handle_p) override;
	void Truncate(FileHandle &handle_p, int64_t size_p) override;
	void CreateDirectory(const string &path_p, optional_ptr<FileOpener> opener_p = nullptr) override;
	void CreateDirectoriesRecursive(const string &path_p, optional_ptr<FileOpener> opener_p = nullptr) override;
	bool DirectoryExists(const string &path_p, optional_ptr<FileOpener> opener_p = nullptr) override;
	bool ListFiles(const string &path_p, const std::function<void(const string &, bool)> &callback_p,
	               FileOpener *opener_p = nullptr) override;
	void MoveFile(const string &source_p, const string &target_p, optional_ptr<FileOpener> opener_p = nullptr) override;
	void RemoveDirectory(const string &path_p, optional_ptr<FileOpener> opener_p = nullptr) override;
	void RemoveFile(const string &path_p, optional_ptr<FileOpener> opener_p = nullptr) override;
	void RemoveFiles(const vector<string> &paths_p, optional_ptr<FileOpener> opener_p = nullptr) override;
	bool TryRemoveFile(const string &path_p, optional_ptr<FileOpener> opener_p = nullptr) override;
	bool FileExists(const string &path_p, optional_ptr<FileOpener> opener_p = nullptr) override;
	bool IsPipe(const string &path_p, optional_ptr<FileOpener> opener_p = nullptr) override;
	bool CanHandleFile(const string &path_p) override;
	bool CanSeek() override;
	bool IsLocalFileSystem() const override;
	string GetName() const override;
	string GetHomeDirectory() override;
	string ExpandPath(const string &path_p) override;
	string PathSeparator(const string &path_p) override;
	bool IsPathAbsolute(const string &path_p) override;
	vector<OpenFileInfo> Glob(const string &path_p, FileOpener *opener_p = nullptr) override;
	bool OnDiskFile(FileHandle &handle_p) override;
	// Accept filepath directly.
	bool IsManuallySet() override;

private:
	unordered_map<string, string> CreateOperatorConfig(const string &uri_p, const OpenDALPath &parsed_path_p,
	                                                   optional_ptr<FileOpener> opener_p) const;
	unique_ptr<opendal::Operator> CreateOperator(const string &uri_p, OpenDALPath &parsed_path_p,
	                                             optional_ptr<FileOpener> opener_p) const;
	const unordered_map<string, string> config;
};

class OpenDALFileHandle : public FileHandle {
	friend class OpenDALFileSystem;

public:
	OpenDALFileHandle(OpenDALFileSystem &fs_p, unique_ptr<opendal::Operator> op_p, string full_path_p, string path_p,
	                  FileOpenFlags flags_p);
	~OpenDALFileHandle() noexcept;
	OpenDALFileHandle(const OpenDALFileHandle &) = delete;
	OpenDALFileHandle &operator=(const OpenDALFileHandle &) = delete;

public:
	virtual idx_t Size() const;
	virtual FileMetadata Stats() const;
	virtual string VersionTag() const;
	virtual void Flush();
	void Close() override;

protected:
	void EnsureOpen() const;

protected:
	unique_ptr<opendal::Operator> op;
	string path;
	bool closed = false;
};

class OpenDALReadHandle : public OpenDALFileHandle {
public:
	OpenDALReadHandle(OpenDALFileSystem &fs_p, unique_ptr<opendal::Operator> op_p, string full_path_p, string path_p,
	                  FileOpenFlags flags_p, FileMetadata metadata_p,
	                  const opendal::ReaderOptions &reader_options_p = {});

	idx_t Size() const override;
	FileMetadata Stats() const override;
	idx_t Read(void *buffer_p, idx_t size_p);
	idx_t Read(void *buffer_p, idx_t size_p, idx_t offset_p);
	void Seek(idx_t offset_p);
	idx_t Tell() const;
	void Close() override;

private:
	idx_t ReadAt(void *buffer_p, idx_t size_p, idx_t offset_p);

private:
	unique_ptr<opendal::Reader> reader;
	idx_t position = 0;
	FileMetadata metadata;
};

class OpenDALWriteHandle : public OpenDALFileHandle {
public:
	OpenDALWriteHandle(OpenDALFileSystem &fs_p, unique_ptr<opendal::Operator> op_p, string full_path_p, string path_p,
	                   FileOpenFlags flags_p, bool initialize_empty_p);
	~OpenDALWriteHandle() noexcept override;

	idx_t Write(const void *buffer_p, idx_t size_p);
	idx_t Write(const void *buffer_p, idx_t size_p, idx_t offset_p);
	idx_t Size() const override;
	idx_t Tell() const;
	void Flush() override;
	void Close() override;

private:
	idx_t WriteAt(const void *buffer_p, idx_t size_p, idx_t offset_p);

private:
	unique_ptr<opendal::Writer> writer;
	idx_t position = 0;
};

} // namespace duckdb
