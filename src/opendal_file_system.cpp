#include "opendal_file_system.hpp"

#include "duckdb/common/exception.hpp"
#include "duckdb/common/file_opener.hpp"
#include "duckdb/common/limits.hpp"
#include "duckdb/common/numeric_utils.hpp"
#include "duckdb/common/types/timestamp.hpp"
#include "duckdb/main/secret/secret_manager.hpp"
#include "opendal_path.hpp"
#include "opendal_config.hpp"
#include "opendal_layer_options.hpp"
#include "opendal_remove_utils.hpp"

#include <opendal.hpp>

#include <chrono>
#include <string_view>
#include <utility>

namespace duckdb {
namespace {

Value OptionalString(const std::optional<string> &value) {
	return value ? Value(*value) : Value(LogicalType::VARCHAR);
}

Value UserMetadata(const opendal::Metadata &metadata) {
	const auto &entries = metadata.UserMetadata();
	if (!entries) {
		return Value(LogicalType::MAP(LogicalType::VARCHAR, LogicalType::VARCHAR));
	}
	vector<Value> keys;
	vector<Value> values;
	for (const auto &entry : *entries) {
		keys.emplace_back(entry.first);
		values.emplace_back(entry.second);
	}
	return Value::MAP(LogicalType::VARCHAR, LogicalType::VARCHAR, std::move(keys), std::move(values));
}

optional<opendal::Metadata> TryStat(opendal::Operator &op, const string &path) {
	try {
		return op.Stat(path);
	} catch (const std::exception &error) {
		// The C++ binding documents the error kind as the prefix of what().
		if (std::string_view(error.what()).rfind("NotFound", 0) == 0) {
			return nullopt;
		}
		throw;
	}
}

FileMetadata ConvertMetadata(const opendal::Metadata &metadata_p) {
	FileMetadata result;
	result.file_size = NumericCast<int64_t>(metadata_p.ContentLength());
	result.file_type = metadata_p.IsFile()  ? FileType::FILE_TYPE_REGULAR
	                   : metadata_p.IsDir() ? FileType::FILE_TYPE_DIR
	                                        : FileType::FILE_TYPE_INVALID;
	if (metadata_p.LastModified()) {
		const auto micros =
		    std::chrono::duration_cast<std::chrono::microseconds>(metadata_p.LastModified()->time_since_epoch())
		        .count();
		result.last_modification_time = Timestamp::FromEpochMicroSeconds(micros);
	}
	result.version_tag = metadata_p.Etag().value_or(string());
	return result;
}

opendal::ReaderOptions GetReaderOptions(opendal::Operator &op, const FileMetadata &metadata) {
	opendal::ReaderOptions options;
	options.content_length_hint = NumericCast<uint64_t>(metadata.file_size);
	// Weak entity tags cannot satisfy an HTTP If-Match comparison.
	const auto &tag = metadata.version_tag;
	if (!tag.empty() && tag.compare(0, 2, "W/") != 0 && tag != "*" && op.Info().read_with_if_match) {
		options.if_match = tag;
	}
	return options;
}

idx_t ReadFromOpenDAL(opendal::Reader &reader_p, void *buffer_p, idx_t size_p) {
	idx_t total_read = 0;
	while (total_read < size_p) {
		const auto read_size = reader_p.Read(static_cast<char *>(buffer_p) + total_read,
		                                     static_cast<std::streamsize>(size_p - total_read));
		if (read_size <= 0) {
			break;
		}
		total_read += static_cast<idx_t>(read_size);
	}
	return total_read;
}

idx_t ReadAtFromOpenDAL(opendal::Reader &reader_p, void *buffer_p, idx_t size_p, idx_t offset_p) {
	idx_t total_read = 0;
	while (total_read < size_p) {
		if (offset_p > NumericLimits<idx_t>::Maximum() - total_read) {
			throw IOException("Read offset exceeds OpenDAL reader range");
		}
		const auto read_size = reader_p.ReadAt(static_cast<char *>(buffer_p) + total_read,
		                                       static_cast<std::streamsize>(size_p - total_read),
		                                       static_cast<uint64_t>(offset_p + total_read));
		if (read_size <= 0) {
			break;
		}
		total_read += static_cast<idx_t>(read_size);
	}
	return total_read;
}

} // namespace

Value OpenDALStatsValue(const opendal::Metadata &metadata_p) {
	const auto mode = metadata_p.IsFile() ? "file" : metadata_p.IsDir() ? "directory" : "unknown";
	Value modified(LogicalType::TIMESTAMP_TZ);
	if (const auto &time = metadata_p.LastModified()) {
		const auto micros = std::chrono::duration_cast<std::chrono::microseconds>(time->time_since_epoch()).count();
		modified = Value::TIMESTAMPTZ(timestamp_tz_t(micros));
	}
	return Value::STRUCT(
	    {{"type", Value(mode)},
	     {"content_length", Value::UBIGINT(metadata_p.ContentLength())},
	     {"cache_control", OptionalString(metadata_p.CacheControl())},
	     {"content_disposition", OptionalString(metadata_p.ContentDisposition())},
	     {"content_md5", OptionalString(metadata_p.ContentMd5())},
	     {"content_type", OptionalString(metadata_p.ContentType())},
	     {"content_encoding", OptionalString(metadata_p.ContentEncoding())},
	     {"etag", OptionalString(metadata_p.Etag())},
	     {"last_modified", std::move(modified)},
	     {"version", OptionalString(metadata_p.Version())},
	     {"is_current", metadata_p.IsCurrent() ? Value::BOOLEAN(*metadata_p.IsCurrent()) : Value(LogicalType::BOOLEAN)},
	     {"is_deleted", Value::BOOLEAN(metadata_p.IsDeleted())},
	     {"content_language", OptionalString(metadata_p.ContentLanguage())},
	     {"user_metadata", UserMetadata(metadata_p)}});
}

OpenDALFileSystem::OpenDALFileSystem(const unordered_map<string, string> &config_p) : config(config_p) {
}

unordered_map<string, string> OpenDALFileSystem::CreateOperatorConfig(const string &uri_p,
                                                                      const OpenDALPath &parsed_path_p,
                                                                      optional_ptr<FileOpener> opener_p) const {
	auto result = config;
	for (const auto &entry : parsed_path_p.uri_config) {
		result[entry.first] = entry.second;
	}
	auto secret_manager = FileOpener::TryGetSecretManager(opener_p);
	auto transaction = FileOpener::TryGetCatalogTransaction(opener_p);
	if (secret_manager && transaction && parsed_path_p.secret_type != OpenDALSecretType::NONE) {
		auto secret_match =
		    secret_manager->LookupSecret(*transaction, uri_p, string(OpenDALSecretTypeName(parsed_path_p.secret_type)));
		if (secret_match.HasMatch()) {
			const auto &secret = secret_match.GetSecret().Cast<KeyValueSecret>();
			for (const auto &entry : secret.secret_map) {
				auto key = entry.first.GetIdentifierName();
				if (key == "bearer_token") {
					key = "token";
				}
				result[key] = entry.second.ToString();
			}
		}
	}
	return result;
}

unique_ptr<opendal::Operator> OpenDALFileSystem::CreateOperator(const string &uri_p, OpenDALPath &parsed_path_p,
                                                                optional_ptr<FileOpener> opener_p) const {
	if (!OpenDALPath::TryParse(uri_p, parsed_path_p)) {
		throw InvalidInputException("Unsupported OpenDAL path prefix: %s", uri_p);
	}
	auto result = CreateOperatorConfig(uri_p, parsed_path_p, opener_p);
	auto options = OpenDALLayerOptions::FromSettings(opener_p).ToOperatorOptions();
	return make_uniq<opendal::Operator>(parsed_path_p.scheme, result, std::move(options));
}

unique_ptr<FileHandle> OpenDALFileSystem::OpenFile(const string &path_p, FileOpenFlags flags_p,
                                                   optional_ptr<FileOpener> opener_p) {
	OpenDALOpenOptions options(flags_p);
	if (path_p.empty()) {
		throw InvalidInputException("OpenDAL path must not be empty");
	}
	if (!options.IsValid()) {
		throw InvalidInputException("Invalid OpenDAL file open options");
	}

	OpenDALPath parsed_path;
	auto op = CreateOperator(path_p, parsed_path, opener_p);
	if (parsed_path.path.empty()) {
		throw InvalidInputException("OpenDAL object path must not be empty");
	}

	// Exists performs a stat internally. Keep that metadata for the read handle.
	const auto read_metadata = options.read ? TryStat(*op, parsed_path.path) : nullopt;
	const bool exists = options.read ? read_metadata.has_value() : op->Exists(parsed_path.path);
	if (flags_p.ExclusiveCreate()) {
		if (exists) {
			if (flags_p.ReturnNullIfExists()) {
				return nullptr;
			}
			throw IOException("OpenDAL object already exists: %s", path_p);
		}
		if (!op->Info().write_with_if_not_exists) {
			throw NotImplementedException("OpenDAL backend does not support exclusive creation");
		}
	}
	if (!exists && !options.create) {
		if (flags_p.ReturnNullIfNotExists()) {
			return nullptr;
		}
		throw IOException("OpenDAL object does not exist: %s", path_p);
	}
	if (read_metadata) {
		auto metadata = ConvertMetadata(*read_metadata);
		const auto reader_options = GetReaderOptions(*op, metadata);
		return make_uniq<OpenDALReadHandle>(*this, std::move(op), path_p, std::move(parsed_path.path), flags_p,
		                                    std::move(metadata), reader_options);
	}
	return make_uniq<OpenDALWriteHandle>(*this, std::move(op), path_p, std::move(parsed_path.path), flags_p,
	                                     !exists || options.truncate);
}

bool OpenDALFileSystem::FileExists(const string &path_p, optional_ptr<FileOpener> opener_p) {
	OpenDALPath parsed_path;
	if (!OpenDALPath::TryParse(path_p, parsed_path) || parsed_path.path.empty()) {
		return false;
	}
	auto op = CreateOperator(path_p, parsed_path, opener_p);
	return op->Exists(parsed_path.path);
}

int64_t OpenDALFileSystem::GetFileSize(FileHandle &handle_p) {
	return handle_p.Cast<OpenDALFileHandle>().Size();
}

void OpenDALFileSystem::Read(FileHandle &handle_p, void *buffer_p, int64_t size_p, idx_t offset_p) {
	if (size_p < 0 || handle_p.Cast<OpenDALReadHandle>().Read(buffer_p, static_cast<idx_t>(size_p), offset_p) !=
	                      static_cast<idx_t>(size_p)) {
		throw IOException("Could not read the requested number of bytes from OpenDAL");
	}
}

void OpenDALFileSystem::Write(FileHandle &handle_p, void *buffer_p, int64_t size_p, idx_t offset_p) {
	if (size_p < 0 || handle_p.Cast<OpenDALWriteHandle>().Write(buffer_p, static_cast<idx_t>(size_p), offset_p) !=
	                      static_cast<idx_t>(size_p)) {
		throw IOException("Could not write the requested number of bytes to OpenDAL");
	}
}

int64_t OpenDALFileSystem::Read(FileHandle &handle_p, void *buffer_p, int64_t size_p) {
	if (size_p < 0) {
		throw InvalidInputException("OpenDAL read size must not be negative");
	}
	return handle_p.Cast<OpenDALReadHandle>().Read(buffer_p, static_cast<idx_t>(size_p));
}

int64_t OpenDALFileSystem::Write(FileHandle &handle_p, void *buffer_p, int64_t size_p) {
	if (size_p < 0) {
		throw InvalidInputException("OpenDAL write size must not be negative");
	}
	return handle_p.Cast<OpenDALWriteHandle>().Write(buffer_p, static_cast<idx_t>(size_p));
}

bool OpenDALFileSystem::Trim(FileHandle &handle_p, idx_t offset_p, idx_t length_p) {
	return false;
}

FileMetadata OpenDALFileSystem::Stats(FileHandle &handle_p) {
	return handle_p.Cast<OpenDALFileHandle>().Stats();
}

optional<FileMetadata> OpenDALFileSystem::GetStatsIfExists(const OpenFileInfo &file_p,
                                                           optional_ptr<FileOpener> opener_p) {
	OpenDALPath parsed_path;
	auto op = CreateOperator(file_p.path, parsed_path, opener_p);
	auto metadata = TryStat(*op, parsed_path.path);
	if (!metadata) {
		return nullopt;
	}
	auto result = ConvertMetadata(*metadata);
	result.extended_file_info.emplace("opendal_stats", OpenDALStatsValue(*metadata));
	return result;
}

timestamp_t OpenDALFileSystem::GetLastModifiedTime(FileHandle &handle_p) {
	return Stats(handle_p).last_modification_time;
}

string OpenDALFileSystem::GetVersionTag(FileHandle &handle_p) {
	return handle_p.Cast<OpenDALFileHandle>().VersionTag();
}

FileType OpenDALFileSystem::GetFileType(FileHandle &handle_p) {
	return Stats(handle_p).file_type;
}

void OpenDALFileSystem::FileSync(FileHandle &handle_p) {
	handle_p.Cast<OpenDALFileHandle>().Flush();
}

void OpenDALFileSystem::Reset(FileHandle &handle_p) {
	handle_p.Cast<OpenDALReadHandle>().Seek(0);
}

void OpenDALFileSystem::Seek(FileHandle &handle_p, idx_t location_p) {
	handle_p.Cast<OpenDALReadHandle>().Seek(location_p);
}

idx_t OpenDALFileSystem::SeekPosition(FileHandle &handle_p) {
	if (handle_p.GetFlags().OpenForReading()) {
		return handle_p.Cast<OpenDALReadHandle>().Tell();
	}
	return handle_p.Cast<OpenDALWriteHandle>().Tell();
}

void OpenDALFileSystem::Truncate(FileHandle &handle_p, int64_t size_p) {
	throw NotImplementedException("OpenDAL truncate is not supported");
}

void OpenDALFileSystem::CreateDirectory(const string &path_p, optional_ptr<FileOpener> opener_p) {
	OpenDALPath parsed_path;
	auto op = CreateOperator(path_p, parsed_path, opener_p);
	if (parsed_path.path.empty()) {
		throw InvalidInputException("OpenDAL directory path must not be empty");
	}
	op->CreateDir(parsed_path.path);
}

void OpenDALFileSystem::CreateDirectoriesRecursive(const string &path_p, optional_ptr<FileOpener> opener_p) {
	CreateDirectory(path_p, opener_p);
}

bool OpenDALFileSystem::DirectoryExists(const string &path_p, optional_ptr<FileOpener> opener_p) {
	OpenDALPath parsed_path;
	if (!OpenDALPath::TryParse(path_p, parsed_path) || parsed_path.path.empty()) {
		return false;
	}
	auto op = CreateOperator(path_p, parsed_path, opener_p);
	auto &path = parsed_path.path;
	if (path.empty()) {
		return false;
	}
	if (path.back() != '/') {
		path += '/';
	}
	// Some object stores return a synthetic directory for every prefix.
	if (!op->GetHints().dir_stat && op->Info().list) {
		auto entries = op->GetLister(path);
		return entries.Next().has_value();
	}
	const auto metadata = TryStat(*op, path);
	return metadata && metadata->IsDir();
}

bool OpenDALFileSystem::ListFiles(const string &path_p, const std::function<void(const string &, bool)> &callback_p,
                                  FileOpener *opener_p) {
	OpenDALPath parsed_path;
	auto op = CreateOperator(path_p, parsed_path, opener_p);
	if (parsed_path.path.empty()) {
		throw InvalidInputException("OpenDAL directory path must not be empty");
	}
	auto lister = op->GetLister(parsed_path.path);
	while (auto entry = lister.Next()) {
		callback_p(entry->path, !entry->path.empty() && entry->path.back() == '/');
	}
	return true;
}

void OpenDALFileSystem::MoveFile(const string &source_p, const string &target_p, optional_ptr<FileOpener> opener_p) {
	OpenDALPath source;
	OpenDALPath target;
	if (!OpenDALPath::TryParse(source_p, source)) {
		throw InvalidInputException("Unsupported OpenDAL path prefix: %s", source_p);
	}
	if (!OpenDALPath::TryParse(target_p, target)) {
		throw InvalidInputException("Unsupported OpenDAL path prefix: %s", target_p);
	}
	if (source.path.empty() || target.path.empty()) {
		throw InvalidInputException("OpenDAL move paths must not be empty");
	}

	// Fast path: same scheme.
	if (source.scheme == target.scheme) {
		auto op = CreateOperator(source_p, source, opener_p);
		op->Rename(source.path, target.path);
		return;
	}

	// Fallback to read and write.
	// TODO(hjiang): parallel read and write.
	auto source_op = CreateOperator(source_p, source, opener_p);
	auto target_op = CreateOperator(target_p, target, opener_p);
	auto data = source_op->Read(source.path);
	target_op->Write(target.path, data);
	source_op->Remove(source.path);
}

void OpenDALFileSystem::RemoveDirectory(const string &path_p, optional_ptr<FileOpener> opener_p) {
	OpenDALPath parsed_path;
	auto op = CreateOperator(path_p, parsed_path, opener_p);
	if (parsed_path.path.empty()) {
		throw InvalidInputException("OpenDAL directory path must not be empty");
	}
	if (op->Info().delete_with_recursive) {
		auto &path = parsed_path.path;
		if (!IsSafeRecursiveRemovePath(path)) {
			throw InvalidInputException("Unsafe OpenDAL directory path");
		}
		if (path.back() != '/') {
			path += '/';
		}
		opendal::DeleteOptions options;
		options.recursive = true;
		op->Remove(path, options);
		return;
	}
	op->Remove(parsed_path.path);
}

void OpenDALFileSystem::RemoveFile(const string &path_p, optional_ptr<FileOpener> opener_p) {
	OpenDALPath parsed_path;
	auto op = CreateOperator(path_p, parsed_path, opener_p);
	if (parsed_path.path.empty()) {
		throw InvalidInputException("OpenDAL object path must not be empty");
	}
	op->Remove(parsed_path.path);
}

void OpenDALFileSystem::RemoveFiles(const vector<string> &paths_p, optional_ptr<FileOpener> opener_p) {
	auto groups = GroupOpenDALRemovePaths(paths_p, [&](const string &path_string, const OpenDALPath &path) {
		return CreateOperatorConfig(path_string, path, opener_p);
	});

	for (const auto &group : groups) {
		auto options = OpenDALLayerOptions::FromSettings(opener_p).ToOperatorOptions();
		auto op = make_uniq<opendal::Operator>(group.scheme, group.config, std::move(options));
		op->RemoveAll(group.paths);
	}
}

bool OpenDALFileSystem::TryRemoveFile(const string &path_p, optional_ptr<FileOpener> opener_p) {
	OpenDALPath parsed_path;
	if (!OpenDALPath::TryParse(path_p, parsed_path) || parsed_path.path.empty()) {
		return false;
	}
	auto op = CreateOperator(path_p, parsed_path, opener_p);
	op->Remove(parsed_path.path);
	return true;
}

bool OpenDALFileSystem::IsPipe(const string &path_p, optional_ptr<FileOpener> opener_p) {
	return false;
}

bool OpenDALFileSystem::CanHandleFile(const string &path_p) {
	OpenDALPath path;
	return OpenDALPath::TryParse(path_p, path);
}

bool OpenDALFileSystem::CanSeek() {
	return true;
}

bool OpenDALFileSystem::IsLocalFileSystem() const {
	return false;
}

string OpenDALFileSystem::GetName() const {
	return string(OPENDALFS_EXTENSION_NAME);
}

string OpenDALFileSystem::GetHomeDirectory() {
	return string();
}

string OpenDALFileSystem::ExpandPath(const string &path_p) {
	return path_p;
}

string OpenDALFileSystem::PathSeparator(const string &path_p) {
	return "/";
}

bool OpenDALFileSystem::IsPathAbsolute(const string &path_p) {
	OpenDALPath path;
	return OpenDALPath::TryParse(path_p, path);
}

vector<OpenFileInfo> OpenDALFileSystem::Glob(const string &path_p, FileOpener *opener_p) {
	OpenDALPath path;
	const bool is_http = OpenDALPath::TryParse(path_p, path) && path.scheme == "http";
	const bool has_glob =
	    is_http ? path_p.find('*') != string::npos || path_p.find('[') != string::npos : HasGlob(path_p);
	if (has_glob) {
		throw InvalidInputException("Globs (`*`) for generic OpenDAL files are not supported");
	}
	return {OpenFileInfo(path_p)};
}

bool OpenDALFileSystem::OnDiskFile(FileHandle &handle_p) {
	return false;
}

bool OpenDALFileSystem::IsManuallySet() {
	return true;
}

OpenDALFileHandle::OpenDALFileHandle(OpenDALFileSystem &fs_p, unique_ptr<opendal::Operator> op_p, string full_path_p,
                                     string path_p, FileOpenFlags flags_p)
    : FileHandle(fs_p, std::move(full_path_p), flags_p), op(std::move(op_p)), path(std::move(path_p)) {
}

OpenDALFileHandle::~OpenDALFileHandle() noexcept {
	Close();
}

void OpenDALFileHandle::EnsureOpen() const {
	if (closed) {
		throw IOException("OpenDAL file handle is closed");
	}
}

idx_t OpenDALFileHandle::Size() const {
	EnsureOpen();
	return static_cast<idx_t>(Stats().file_size);
}

FileMetadata OpenDALFileHandle::Stats() const {
	EnsureOpen();
	return ConvertMetadata(op->Stat(path));
}

string OpenDALFileHandle::VersionTag() const {
	return Stats().version_tag;
}

void OpenDALFileHandle::Flush() {
	EnsureOpen();
}

void OpenDALFileHandle::Close() {
	closed = true;
}

OpenDALReadHandle::OpenDALReadHandle(OpenDALFileSystem &fs_p, unique_ptr<opendal::Operator> op_p, string full_path_p,
                                     string path_p, FileOpenFlags flags_p, FileMetadata metadata_p,
                                     const opendal::ReaderOptions &reader_options_p)
    : OpenDALFileHandle(fs_p, std::move(op_p), std::move(full_path_p), std::move(path_p), flags_p),
      reader(make_uniq<opendal::Reader>(op->GetReader(path, reader_options_p))), metadata(std::move(metadata_p)) {
}

idx_t OpenDALReadHandle::Size() const {
	return static_cast<idx_t>(Stats().file_size);
}

FileMetadata OpenDALReadHandle::Stats() const {
	EnsureOpen();
	return metadata;
}

idx_t OpenDALReadHandle::ReadAt(void *buffer_p, idx_t size_p, idx_t offset_p) {
	if (size_p == 0) {
		return 0;
	}
	if (!buffer_p) {
		throw InvalidInputException("read buffer must not be null");
	}

	if (size_p > static_cast<idx_t>(NumericLimits<std::streamsize>::Maximum())) {
		throw IOException("Read size exceeds OpenDAL reader range");
	}
	return ReadAtFromOpenDAL(*reader, buffer_p, size_p, offset_p);
}

idx_t OpenDALReadHandle::Read(void *buffer_p, idx_t size_p) {
	EnsureOpen();
	if (size_p == 0) {
		return 0;
	}
	if (!buffer_p) {
		throw InvalidInputException("read buffer must not be null");
	}
	if (position > static_cast<idx_t>(NumericLimits<std::streamoff>::Maximum())) {
		throw IOException("Read offset exceeds OpenDAL reader range");
	}
	if (size_p > static_cast<idx_t>(NumericLimits<std::streamsize>::Maximum())) {
		throw IOException("Read size exceeds OpenDAL reader range");
	}
	const auto read_size = ReadFromOpenDAL(*reader, buffer_p, size_p);
	position += read_size;
	return read_size;
}

idx_t OpenDALReadHandle::Read(void *buffer_p, idx_t size_p, idx_t offset_p) {
	EnsureOpen();
	return ReadAt(buffer_p, size_p, offset_p);
}

void OpenDALReadHandle::Seek(idx_t offset_p) {
	EnsureOpen();
	if (offset_p > static_cast<idx_t>(NumericLimits<std::streamoff>::Maximum())) {
		throw IOException("Seek offset exceeds OpenDAL reader range");
	}
	reader->Seek(static_cast<std::streamoff>(offset_p), std::ios_base::beg);
	position = offset_p;
}

idx_t OpenDALReadHandle::Tell() const {
	EnsureOpen();
	return position;
}

void OpenDALReadHandle::Close() {
	if (closed) {
		return;
	}
	reader.reset();
	OpenDALFileHandle::Close();
}

OpenDALWriteHandle::OpenDALWriteHandle(OpenDALFileSystem &fs_p, unique_ptr<opendal::Operator> op_p, string full_path_p,
                                       string path_p, FileOpenFlags flags_p, bool initialize_empty_p)
    : OpenDALFileHandle(fs_p, std::move(op_p), std::move(full_path_p), std::move(path_p), flags_p) {
	if (flags_p.ExclusiveCreate()) {
		// A preliminary empty write would cause our own conditional upload to fail.
		opendal::WriteOptions options;
		options.if_not_exists = true;
		writer = make_uniq<opendal::Writer>(op->GetWriter(path, options));
		return;
	}
	if (initialize_empty_p) {
		op->Write(path, std::string_view());
	}
	writer = make_uniq<opendal::Writer>(op->GetWriter(path));
}

OpenDALWriteHandle::~OpenDALWriteHandle() noexcept {
	Close();
}

idx_t OpenDALWriteHandle::WriteAt(const void *buffer_p, idx_t size_p, idx_t offset_p) {
	if (size_p == 0) {
		return 0;
	}
	if (!buffer_p) {
		throw InvalidInputException("write buffer must not be null");
	}
	writer->Write(std::string_view(static_cast<const char *>(buffer_p), size_p));
	return size_p;
}

idx_t OpenDALWriteHandle::Write(const void *buffer_p, idx_t size_p) {
	return Write(buffer_p, size_p, position);
}

idx_t OpenDALWriteHandle::Write(const void *buffer_p, idx_t size_p, idx_t offset_p) {
	EnsureOpen();
	if (offset_p != position) {
		throw IOException("Non-sequential OpenDAL writes are not supported");
	}
	const auto write_size = WriteAt(buffer_p, size_p, offset_p);
	position += write_size;
	return write_size;
}

idx_t OpenDALWriteHandle::Tell() const {
	EnsureOpen();
	return position;
}

idx_t OpenDALWriteHandle::Size() const {
	EnsureOpen();
	return position;
}

void OpenDALWriteHandle::Flush() {
	EnsureOpen();
	writer->Flush();
}

void OpenDALWriteHandle::Close() {
	if (closed) {
		return;
	}
	auto pending = std::move(writer);
	OpenDALFileHandle::Close();
	pending->Close();
}

} // namespace duckdb
