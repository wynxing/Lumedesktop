#include "core/widget/widget_bundle_store.h"
#include "core/widget/widget_descriptor.h"
#include "vendor/nlohmann/json.hpp"
#include <algorithm>
#include <cctype>
#include <string_view>

namespace lume::widget {
namespace {

bool EndsWith(std::string_view text, std::string_view suffix) noexcept {
    return text.size() >= suffix.size() &&
           text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0;
}

bool ContainsCorruptSuffix(std::string_view key) noexcept {
    return key.find(".corrupt") != std::string_view::npos;
}

bool IsTransientKey(std::string_view key) noexcept {
    return EndsWith(key, ".tmp");
}

bool IsBackupKey(std::string_view key) noexcept {
    return EndsWith(key, ".bak");
}

std::string NormalizeSlashes(std::string_view path) {
    std::string out(path);
    for (char& ch : out) {
        if (ch == '\\') ch = '/';
    }
    while (out.size() > 1 && out.back() == '/') out.pop_back();
    return out;
}

void SplitPath(std::string_view path, std::string& dir, std::string& file) {
    const std::string normalized = NormalizeSlashes(path);
    const auto slash = normalized.find_last_of('/');
    if (slash == std::string::npos) {
        dir.clear();
        file = normalized;
    } else {
        dir = normalized.substr(0, slash);
        file = normalized.substr(slash + 1);
    }
}

bool EqualAsciiFold(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

bool ParseBundleDocument(const std::string& raw, std::map<std::string, std::string>& entries) {
    if (raw.empty() || raw.size() > WidgetBundleStore::kMaxBundleBytes) return false;
    const auto doc = nlohmann::json::parse(raw, nullptr, false);
    if (!doc.is_object() || doc.value("version", 0) != 1) return false;
    const auto it = doc.find("entries");
    if (it == doc.end() || !it->is_object()) return false;
    std::map<std::string, std::string> parsed;
    for (auto entry = it->begin(); entry != it->end(); ++entry) {
        if (entry.key().empty() || !entry.value().is_string()) continue;
        parsed.emplace(entry.key(), entry.value().get<std::string>());
    }
    entries = std::move(parsed);
    return true;
}

}  // namespace

WidgetBundleStore::WidgetBundleStore(settings::IFileStore& underlying, std::string bundlePath)
    : underlying_(underlying), bundlePath_(std::move(bundlePath)) {
    std::string file;
    SplitPath(bundlePath_, bundleDir_, file);
}

std::string WidgetBundleStore::BundleKey(const std::string& path) const {
    if (path.empty()) return {};
    std::string dir, file;
    SplitPath(path, dir, file);
    if (file.empty()) return {};
    if (!bundlePath_.empty() && NormalizeSlashes(path) == NormalizeSlashes(bundlePath_)) return {};
    if (!dir.empty() && !bundleDir_.empty() && !EqualAsciiFold(dir, bundleDir_)) return {};
    if (!IsKnownWidgetFileName(file)) return {};
    return file;
}

void WidgetBundleStore::EnsureLoadedLocked() const {
    if (loaded_) return;
    loaded_ = true;
    entries_.clear();
    if (bundlePath_.empty()) return;
    std::string raw;
    if (underlying_.ReadBounded(bundlePath_, kMaxBundleBytes, raw) && ParseBundleDocument(raw, entries_)) {
        return;
    }
    if (underlying_.ReadBounded(bundlePath_ + ".bak", kMaxBundleBytes, raw)) {
        ParseBundleDocument(raw, entries_);
    }
}

bool WidgetBundleStore::FlushLocked() {
    if (bundlePath_.empty()) return true;
    nlohmann::json object = nlohmann::json::object();
    for (const auto& [key, val] : entries_) {
        object[key] = val;
    }
    const std::string encoded = nlohmann::json{{"version", 1}, {"entries", std::move(object)}}.dump();
    if (encoded.size() > kMaxBundleBytes) return false;

    const std::string temporary = bundlePath_ + ".tmp";
    const std::string backup = bundlePath_ + ".bak";
    const std::string backupTmp = bundlePath_ + ".bak.tmp";
    const auto fail = [&] {
        underlying_.Remove(temporary);
        underlying_.Remove(backupTmp);
        return false;
    };
    if (!underlying_.Write(temporary, encoded)) return fail();
    std::string existing;
    std::map<std::string, std::string> existingEntries;
    if (underlying_.Exists(bundlePath_) &&
        underlying_.ReadBounded(bundlePath_, kMaxBundleBytes, existing) &&
        ParseBundleDocument(existing, existingEntries)) {
        if (!underlying_.Write(backupTmp, existing) || !underlying_.Rename(backupTmp, backup)) {
            return fail();
        }
    }
    if (!underlying_.Rename(temporary, bundlePath_)) return fail();
    return true;
}

bool WidgetBundleStore::Read(const std::string& path, std::string& out) const {
    return ReadBounded(path, kMaxEntryBytes, out);
}

bool WidgetBundleStore::ReadBounded(const std::string& path, std::size_t limit, std::string& out) const {
    const std::string key = BundleKey(path);
    if (key.empty()) return underlying_.ReadBounded(path, limit, out);

    std::lock_guard<std::mutex> lock(mutex_);
    EnsureLoadedLocked();
    if (const auto staged = staged_.find(key); staged != staged_.end()) {
        if (staged->second.size() > limit) return false;
        out = staged->second;
        return true;
    }
    if (IsBackupKey(key)) {
        if (const auto bak = backups_.find(key); bak != backups_.end()) {
            if (bak->second.size() > limit) return false;
            out = bak->second;
            return true;
        }
    }
    if (const auto found = entries_.find(key); found != entries_.end()) {
        if (found->second.size() > limit) return false;
        out = found->second;
        return true;
    }
    return underlying_.ReadBounded(path, limit, out);
}

bool WidgetBundleStore::Exists(const std::string& path) const {
    const std::string key = BundleKey(path);
    if (key.empty()) return underlying_.Exists(path);

    std::lock_guard<std::mutex> lock(mutex_);
    EnsureLoadedLocked();
    if (staged_.count(key) != 0) return true;
    if (IsBackupKey(key) && backups_.count(key) != 0) return true;
    if (entries_.count(key) != 0) return true;
    return underlying_.Exists(path);
}

bool WidgetBundleStore::Write(const std::string& path, const std::string& value) {
    const std::string key = BundleKey(path);
    if (key.empty()) return underlying_.Write(path, value);
    if (value.size() > kMaxEntryBytes) return false;

    std::lock_guard<std::mutex> lock(mutex_);
    EnsureLoadedLocked();
    if (IsTransientKey(key)) {
        staged_[key] = value;
        return true;
    }
    if (IsBackupKey(key)) {
        backups_[key] = value;
        return true;
    }
    entries_[key] = value;
    return FlushLocked();
}

bool WidgetBundleStore::Rename(const std::string& from, const std::string& to) {
    const std::string fromKey = BundleKey(from);
    const std::string toKey = BundleKey(to);
    if (fromKey.empty() && toKey.empty()) return underlying_.Rename(from, to);

    std::lock_guard<std::mutex> lock(mutex_);
    EnsureLoadedLocked();
    if (fromKey.empty()) {
        std::string payload;
        if (!underlying_.ReadBounded(from, kMaxEntryBytes, payload)) return false;
        entries_[toKey] = std::move(payload);
        if (!FlushLocked()) return false;
        underlying_.Remove(from);
        return true;
    }
    if (toKey.empty()) {
        std::string payload;
        if (const auto stagedIt = staged_.find(fromKey); stagedIt != staged_.end()) payload = stagedIt->second;
        else if (const auto entryIt = entries_.find(fromKey); entryIt != entries_.end()) payload = entryIt->second;
        else return false;
        if (!underlying_.Write(to, payload)) return false;
        staged_.erase(fromKey);
        if (entries_.erase(fromKey) > 0) FlushLocked();
        return true;
    }

    std::string payload;
    bool fromStaged = false;
    bool fromEntries = false;
    if (const auto stagedIt = staged_.find(fromKey); stagedIt != staged_.end()) {
        payload = stagedIt->second;
        fromStaged = true;
    } else if (const auto entryIt = entries_.find(fromKey); entryIt != entries_.end()) {
        payload = entryIt->second;
        fromEntries = true;
    } else if (!underlying_.ReadBounded(from, kMaxEntryBytes, payload)) {
        return false;
    }

    if (ContainsCorruptSuffix(toKey)) {
        if (fromEntries) {
            entries_.erase(fromKey);
            if (!FlushLocked()) {
                entries_[fromKey] = std::move(payload);
                return false;
            }
        } else {
            staged_.erase(fromKey);
        }
        return true;
    }

    if (IsBackupKey(toKey)) {
        backups_[toKey] = std::move(payload);
        if (fromStaged) staged_.erase(fromKey);
        return true;
    }

    if (IsTransientKey(toKey)) {
        staged_[toKey] = std::move(payload);
        if (fromStaged) staged_.erase(fromKey);
        return true;
    }

    const auto previous = entries_.find(toKey);
    std::string rollback;
    const bool hadPrevious = previous != entries_.end();
    if (hadPrevious) rollback = previous->second;

    entries_[toKey] = std::move(payload);
    if (fromEntries && fromKey != toKey) entries_.erase(fromKey);
    if (!FlushLocked()) {
        if (hadPrevious) entries_[toKey] = std::move(rollback);
        else entries_.erase(toKey);
        return false;
    }
    if (fromStaged) staged_.erase(fromKey);
    return true;
}

bool WidgetBundleStore::Remove(const std::string& path) {
    const std::string key = BundleKey(path);
    if (key.empty()) return underlying_.Remove(path);

    std::lock_guard<std::mutex> lock(mutex_);
    EnsureLoadedLocked();
    staged_.erase(key);
    backups_.erase(key);
    bool removedFromBundle = false;
    if (entries_.erase(key) > 0) {
        removedFromBundle = FlushLocked();
    }
    const bool removedLegacy = underlying_.Remove(path);
    return removedFromBundle || removedLegacy;
}

bool WidgetBundleStore::ReadEntry(const std::string& key, std::string& out) const {
    if (key.empty()) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    EnsureLoadedLocked();
    const auto found = entries_.find(key);
    if (found == entries_.end()) return false;
    out = found->second;
    return true;
}

bool WidgetBundleStore::WriteEntry(const std::string& key, const std::string& value) {
    if (key.empty() || value.size() > kMaxEntryBytes) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    EnsureLoadedLocked();
    entries_[key] = value;
    return FlushLocked();
}

bool WidgetBundleStore::RemoveEntry(const std::string& key) {
    if (key.empty()) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    EnsureLoadedLocked();
    if (entries_.erase(key) == 0) return false;
    return FlushLocked();
}

bool WidgetBundleStore::MigrateLegacyFile(const std::string& path, bool removeLegacy) {
    const std::string key = BundleKey(path);
    if (key.empty()) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    EnsureLoadedLocked();
    if (entries_.count(key) != 0) return true;
    std::string payload;
    if (!underlying_.ReadBounded(path, kMaxEntryBytes, payload)) return false;
    entries_[key] = std::move(payload);
    if (!FlushLocked()) {
        entries_.erase(key);
        return false;
    }
    if (removeLegacy) underlying_.Remove(path);
    return true;
}

std::size_t WidgetBundleStore::EntryCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    EnsureLoadedLocked();
    return entries_.size();
}

std::vector<std::string> WidgetBundleStore::Keys() const {
    std::lock_guard<std::mutex> lock(mutex_);
    EnsureLoadedLocked();
    std::vector<std::string> keys;
    keys.reserve(entries_.size());
    for (const auto& entry : entries_) keys.push_back(entry.first);
    return keys;
}

void WidgetBundleStore::Reload() {
    std::lock_guard<std::mutex> lock(mutex_);
    loaded_ = false;
    entries_.clear();
    staged_.clear();
    backups_.clear();
    EnsureLoadedLocked();
}

}  // namespace lume::widget
