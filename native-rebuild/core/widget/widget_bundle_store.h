#pragma once
#include "core/settings/file_store.h"
#include <cstddef>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace lume::widget {

// Consolidates per-widget preference and sidecar JSON files under a single
// compact widgets.json document via atomic write/rename, while falling back
// transparently to legacy per-file paths on read and keeping non-widget files
// untouched on disk.
class WidgetBundleStore final : public settings::IFileStore {
public:
    static constexpr std::size_t kMaxBundleBytes = 4 * 1024 * 1024;
    static constexpr std::size_t kMaxEntryBytes = 1024 * 1024;

    WidgetBundleStore(settings::IFileStore& underlying, std::string bundlePath);

    bool Read(const std::string& path, std::string& out) const override;
    bool ReadBounded(const std::string& path, std::size_t limit, std::string& out) const override;
    bool Exists(const std::string& path) const override;
    bool Write(const std::string& path, const std::string& value) override;
    bool Rename(const std::string& from, const std::string& to) override;
    bool Remove(const std::string& path) override;

    bool ReadEntry(const std::string& key, std::string& out) const;
    bool WriteEntry(const std::string& key, const std::string& value);
    bool RemoveEntry(const std::string& key);
    bool MigrateLegacyFile(const std::string& path, bool removeLegacy = false);
    std::size_t EntryCount() const;
    std::vector<std::string> Keys() const;
    const std::string& BundlePath() const noexcept { return bundlePath_; }
    void Reload();

private:
    std::string BundleKey(const std::string& path) const;
    void EnsureLoadedLocked() const;
    bool FlushLocked();

    settings::IFileStore& underlying_;
    std::string bundlePath_;
    std::string bundleDir_;
    mutable std::mutex mutex_;
    mutable bool loaded_ = false;
    mutable std::map<std::string, std::string> entries_;
    std::map<std::string, std::string> staged_;
    std::map<std::string, std::string> backups_;
};

}  // namespace lume::widget
