// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "picker.h"

#include "newitem.h"
#include "wire.h"

#include <QDir>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QPromise>
#include <QScopeGuard>
#include <QThreadPool>
#include <QUrl>

#include <cerrno>
#include <memory>
#include <type_traits>
#include <utility>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace vela::files {

namespace {

// Only values cross the thread boundary. Closing this window drops the
// receiver, even when a slow mount has not returned yet.
template <typename Work, typename Done> void run(QObject* owner, Work work, Done done)
{
    using T = std::invoke_result_t<Work>;
    auto watcher = std::make_unique<QFutureWatcher<T>>();
    auto result = std::make_shared<QPromise<T>>();
    QObject::connect(
        watcher.get(), &QFutureWatcherBase::finished, owner, [watcher = watcher.get(), done = std::move(done)] {
            watcher->deleteLater();
            done(watcher->result());
        });
    result->start();
    watcher->setFuture(result->future());
    // Transfer the configured watcher before the worker can finish.
    watcher.release()->setParent(owner);
    QThreadPool::globalInstance()->start([result, work] {
        result->addResult(work());
        result->finish();
    });
}

QStringList strings(const QJsonValue& value)
{
    return value.toVariant().toStringList();
}

struct Visit {
    QString folder;
    QString selection;
    QString id {};
};

Visit resolve(QString address, const QString& base, bool initial, bool save)
{
    if (!initial) {
        if (address.startsWith(QLatin1String("file:"))) {
            const QUrl url(address);
            if (!url.isLocalFile() || (!url.host().isEmpty() && url.host() != QLatin1String("localhost"))) {
                return {};
            }
            address = url.toLocalFile();
        }
        if (address == QLatin1String("~") || address.startsWith(QLatin1String("~/"))) {
            address = QDir::homePath() + address.mid(1);
        }
        if (!address.isEmpty() && !address.startsWith(u'/')) {
            address = QDir(base).filePath(address);
        }
    }
    if (!address.startsWith(u'/') || address.contains(QChar::Null)) {
        return {};
    }
    const QFileInfo item(QDir::cleanPath(address));
    if (item.isDir() && item.isReadable() && item.isExecutable()) {
        return { item.absoluteFilePath(), {} };
    }
    if ((item.isFile() || (save && !item.exists())) && chooser::isName(QFile::encodeName(item.fileName()))) {
        const QFileInfo parent(item.absolutePath());
        if (parent.isDir() && parent.isReadable() && parent.isExecutable()) {
            return { parent.absoluteFilePath(), item.absoluteFilePath() };
        }
    }
    return {};
}

bool present(const QString& path, const QString& id)
{
    return !id.isEmpty() && removal::directoryKey(removal::directoryObject(path)) == id;
}

removal::Identity observed(const QString& path)
{
    return removal::identifyForOpen(path, removal::directoryObject(QFileInfo(path).absolutePath()));
}

struct Pick {
    QString path;
    removal::Identity identity;
    bool directory = false;

    bool current() const { return identity.valid() && identity.sameEntry(observed(path)); }
};

struct Decision {
    enum Status { Chosen, Enter, Overwrite, Changed, CannotRead, CannotSave, BadName, Empty };
    Status status = Empty;
    QJsonArray paths {};
    QString target {};
    QString key {};
};

QString encoded(const QByteArray& path)
{
    return QString::fromLatin1(path.toBase64());
}

// There is no directory entry to probe for another name in this batch.
// Keep canonically equivalent spellings and case variants apart even on
// removable drives and network shares. Only compare keys. Return the
// original bytes, including names outside the local encoding.
QByteArray batchKey(const QByteArray& leaf)
{
    const auto text = chooser::localText(leaf);
    auto key = text.isEmpty() ? leaf.toLower()
                              : text.toUpper().toCaseFolded().normalized(QString::NormalizationForm_D).toUtf8();
    while (key.endsWith('.') || key.endsWith(' ')) {
        key.chop(1);
    }
    return key;
}

// SaveFiles returns one free name per input, in order, even for equal
// suggestions. Never create a placeholder or follow a dangling link.
Decision availableNames(const QString& folder, const QJsonArray& names)
{
    QByteArray prefix = QFile::encodeName(folder);
    const int fd = ::open(prefix.constData(), O_DIRECTORY | O_PATH | O_CLOEXEC);
    if (fd < 0) {
        return { Decision::Changed };
    }
    const auto release = qScopeGuard([fd] { ::close(fd); });
    const auto key = removal::directoryKey(removal::directoryObject(fd));
    if (key.isEmpty()) {
        return { Decision::Changed };
    }
    if (!prefix.endsWith('/')) {
        prefix += '/';
    }
    QSet<QByteArray> used;
    QHash<QByteArray, int> next;
    QJsonArray paths;
    for (const auto& value : names) {
        const auto name = chooser::unbase64(value.toString());
        if (!chooser::isName(name)) {
            return { Decision::BadName };
        }
        int& serial = next[batchKey(name)];
        const auto dot = name.lastIndexOf('.');
        const auto stem = dot > 0 ? name.left(dot) : name;
        const auto extension = dot > 0 ? name.mid(dot) : QByteArray();
        for (;;) {
            if (serial > 100000) {
                return { Decision::CannotSave };
            }
            const auto leaf = serial ? stem + " (" + QByteArray::number(serial) + ')' + extension : name;
            ++serial;
            const auto leafKey = batchKey(leaf);
            if (used.contains(leafKey)) {
                continue;
            }
            const auto path = prefix + leaf;
            struct stat st { };
            if (::fstatat(fd, leaf.constData(), &st, AT_SYMLINK_NOFOLLOW) == 0) {
                continue;
            }
            if (errno != ENOENT) {
                return { Decision::CannotSave };
            }
            used.insert(leafKey);
            paths.append(encoded(path));
            break;
        }
    }
    if (!present(folder, key)) {
        return { Decision::Changed };
    }
    return { Decision::Chosen, paths };
}

struct Selection {
    QString directory;
    QString id;
    QList<Pick> items;
    QString method;
    bool folders = false;
    QString name;
    QJsonArray batch;
    QString approved;
    QString expected;

    Decision decide() const;
};

Decision Selection::decide() const
{
    if (!present(directory, id)) {
        return { Decision::Changed };
    }
    QStringList paths;
    for (const auto& item : items) {
        // Open a growing log or download by object identity. Overwrite
        // approval below additionally checks the version shown to the user.
        if (!item.current()) {
            return { Decision::Changed };
        }
        const QFileInfo info(item.path);
        if (!info.exists() || !info.isReadable() || item.directory != info.isDir()) {
            return { Decision::CannotRead };
        }
        if (item.directory && !folders && items.size() == 1) {
            return { Decision::Enter, {}, item.path };
        }
        // Select All may include folders when the caller wants files.
        if (info.isDir() == folders && (folders || info.isFile())) {
            paths.append(item.path);
        }
    }
    if (folders && items.isEmpty()) {
        paths.append(directory);
    }
    if (method == QLatin1String("OpenFile")) {
        QJsonArray picked;
        for (const auto& path : std::as_const(paths)) {
            picked.append(encoded(QFile::encodeName(path)));
        }
        return { picked.isEmpty() ? Decision::Empty : Decision::Chosen, picked };
    }
    // Search results can be several levels below the address bar. Saving
    // over a selected file must ask about that exact file, even when a
    // namesake also exists in the root of the search.
    auto target = folders ? paths.value(0) : directory;
    if (!folders && paths.size() == 1) {
        const QFileInfo selected(paths.constFirst());
        if (selected.fileName() == name) {
            target = selected.absolutePath();
        }
    }
    if (target.isEmpty() || !QFileInfo(target).isWritable() || !QFileInfo(target).isExecutable()) {
        return { Decision::CannotSave };
    }
    if (folders) {
        return availableNames(target, batch);
    }
    if (!chooser::isName(QFile::encodeName(name))) {
        return { Decision::BadName };
    }
    const auto path = QDir(target).filePath(name);
    const auto bytes = QFile::encodeName(path);
    struct stat st { };
    if (::lstat(bytes.constData(), &st) == 0) {
        const QFileInfo existing(path);
        if (existing.isDir()) {
            return { Decision::Enter, {}, path };
        }
        if (!existing.isFile()) {
            return { Decision::CannotSave };
        }
        auto key = removal::entryKey(path);
        if (key.isEmpty()) {
            return { Decision::Changed };
        }
        // Confirm both the selected name and the file it points to. A
        // new target can appear without changing the symlink itself.
        if (S_ISLNK(st.st_mode)) {
            const auto targetKey = removal::entryKey(existing.canonicalFilePath());
            if (targetKey.isEmpty()) {
                return { Decision::Changed };
            }
            key += u'/' + targetKey;
        }
        if (approved.isEmpty()) {
            return { Decision::Overwrite, {}, path, key };
        }
        if (approved != path || expected != key) {
            return { Decision::Changed };
        }
    } else if (errno != ENOENT || !approved.isEmpty()) {
        return { approved.isEmpty() ? Decision::CannotSave : Decision::Changed };
    }
    return { Decision::Chosen, { encoded(bytes) } };
}

} // namespace

Picker::Picker(const QJsonObject& request, QObject* parent)
    : QObject(parent)
    , m_request(request)
    , m_folder(nullptr, request["multiple"].toBool() ? FolderModel::Use::PickMany : FolderModel::Use::PickOne)
    , m_name(request["name"].toString())
    , m_filter(request["filter"].toInt(-1))
{
    m_options = request.toVariantMap();
    QStringList names;
    const auto files = request["files"].toArray();
    for (const auto& value : files) {
        const auto bytes = chooser::unbase64(value.toString());
        const auto text = chooser::localText(bytes);
        names.append(text.isEmpty() ? QString::fromLatin1(bytes.toPercentEncoding()) : text);
    }
    m_options.insert(QStringLiteral("names"), names);
    const auto choices = request["choices"].toArray();
    for (const auto& option : choices) {
        m_answers.append(option.toObject().value("initial").toInt());
    }
    updateFilter();
    connect(&m_folder, &FolderModel::selectionEdited, this, [this] {
        changed();
        m_addressFile.clear();
        m_selectedSave.clear();
        m_chosenCount = m_folder.selectionCount();
        if (m_request["method"] == QLatin1String("SaveFile") && m_folder.selectionCount() == 1) {
            const int row = m_folder.selectedRows().constFirst();
            if (!m_folder.isDirAt(row)) {
                const auto path = m_folder.pathAt(row);
                // A SaveFile basename in the current folder can be
                // reconfirmed even if the old item has been replaced.
                m_chosenCount = 0;
                setName(QFileInfo(path).fileName());
                if (QFileInfo(path).absolutePath() != m_folder.path()) {
                    m_selectedSave = path;
                }
            }
        }
    });
    // A new query deliberately clears the choice, unlike a watcher
    // refresh. Retire a check already in flight but keep the nested
    // SaveFile guard until the user edits the name or chooses again.
    connect(&m_folder, &FolderModel::searchChanged, this, [this] {
        m_chosenCount = 0;
        m_addressFile.clear();
        changed();
    });
    connect(&m_folder, &FolderModel::loadingChanged, this, &Picker::selectAddress);
    connect(&m_folder, &FolderModel::pathChanged, this, &Picker::changed);
}

void Picker::setError(const QString& message)
{
    if (m_error != message) {
        m_error = message;
        emit errorChanged();
    }
}

void Picker::setBusy(bool busy)
{
    if (m_busy != busy) {
        m_busy = busy;
        emit busyChanged();
    }
}

void Picker::changed()
{
    ++m_revision;
    m_overwrite.clear();
    m_replaceKey.clear();
    setError({});
}

void Picker::setName(const QString& name)
{
    if (name != m_name) {
        m_addressFile.clear();
        m_selectedSave.clear();
        m_name = name;
        ++m_nameRevision;
        changed();
        emit nameChanged();
    }
}

void Picker::setFilter(int index)
{
    if (index >= 0 && index < m_request["filters"].toArray().size() && index != m_filter) {
        m_filter = index;
        changed();
        updateFilter();
        emit filterChanged();
    }
}

void Picker::updateFilter()
{
    const auto all = m_request["filters"].toArray();
    const auto filter = all.at(m_filter).toObject();
    m_folder.setFileFilter(m_request["directory"].toBool(), strings(filter["globs"]), strings(filter["types"]));
}

void Picker::answer(int row, int option)
{
    if (row < 0 || row >= m_answers.size() || option < 0) {
        return;
    }
    const auto choice = m_request["choices"].toArray().at(row).toObject();
    if (option < (choice["toggle"].toBool() ? 2 : choice["items"].toArray().size())) {
        m_answers[row] = option;
        changed();
    }
}

void Picker::writable(bool requested)
{
    m_writable = requested;
    changed();
}

void Picker::begin()
{
    if (m_folder.path().isEmpty()) {
        visit(m_request["file"].toString(), true);
    }
}

void Picker::go(const QString& address)
{
    visit(address, false);
}

void Picker::cancelVisit()
{
    // A new address or search is relative to the folder still on screen.
    // On startup let the first folder arrive, even if the draft is abandoned.
    if (!m_visiting || m_done || m_folder.path().isEmpty()) {
        return;
    }
    ++m_visit;
    m_volume.clear();
    m_visiting = false;
    setBusy(false);
}

bool Picker::startVisit()
{
    if (m_done || (m_busy && !m_visiting)) {
        return false;
    }
    changed();
    ++m_branch;
    m_addressFile.clear();
    m_volume.clear();
    ++m_visit;
    m_visiting = true;
    setBusy(true);
    return true;
}

void Picker::openVolume(const QString& volume)
{
    if (volume.isEmpty() || !startVisit()) {
        return;
    }
    // A drive can take time to authorize. Repeated activation joins
    // the same request. Navigating away retires its destination.
    m_volume = volume;
    if (!m_mounts.contains(volume)) {
        m_mounts.insert(volume);
        emit mountRequested(volume);
    }
}

void Picker::mounted(const QString& volume, const QString& path, const QString& error)
{
    if (!m_mounts.remove(volume) || m_done || m_volume != volume) {
        return;
    }
    m_volume.clear();
    if (error.isEmpty() && path.startsWith(u'/')) {
        go(path);
        return;
    }
    m_visiting = false;
    setBusy(false);
    setError(error);
}

void Picker::visit(const QString& address, bool initial)
{
    if (!startVisit()) {
        return;
    }
    const auto ticket = m_visit;
    const auto nameRevision = m_nameRevision;
    const auto base = m_folder.path();
    const auto preferred = m_request["folder"].toString();
    const bool save = m_request["method"] == QLatin1String("SaveFile");
    run(
        this,
        [address, base, preferred, initial, save] {
            auto result = resolve(address, base, initial, save);
            if (initial && result.folder.isEmpty()) {
                auto alternative = resolve(preferred, {}, true, false);
                result.folder = alternative.selection.isEmpty() ? alternative.folder : QString();
                if (result.folder.isEmpty()) {
                    result.folder = QDir::homePath();
                }
            }
            if (!result.folder.isEmpty()) {
                result.id = removal::directoryKey(removal::directoryObject(result.folder));
            }
            return result;
        },
        [this, save, initial, ticket, nameRevision](const Visit& next) {
            if (m_done || ticket != m_visit) {
                return;
            }
            m_visiting = false;
            setBusy(false);
            if (next.id.isEmpty()) {
                setError(tr("This location is not available."));
                return;
            }
            m_folder.setVisitedPath(next.folder, next.id);
            m_folder.setCurrentIndex(-1);
            m_folder.clearSelection();
            // The folder may still be the requested destination after a
            // slow lookup. A newer edit supersedes the basename and selection.
            if (!next.selection.isEmpty() && (!save || nameRevision == m_nameRevision)) {
                if (save && (!initial || m_name.isEmpty())) {
                    setName(QFileInfo(next.selection).fileName());
                }
                if (QFileInfo(next.selection).fileName().startsWith(u'.')) {
                    m_folder.setShowHidden(true);
                }
                if (!save || m_name == QFileInfo(next.selection).fileName()) {
                    m_addressFile = next.selection;
                    selectAddress();
                }
            }
            emit entered(next.folder);
        });
}

void Picker::selectAddress()
{
    if (m_done || m_addressFile.isEmpty() || m_folder.loading()) {
        return;
    }
    // Resolve only against this complete listing. selectPath also tells
    // the active view to reveal the selection after a model reset.
    m_folder.selectPath(std::exchange(m_addressFile, {}));
    if (!m_folder.selectionCount() && m_request["method"] != QLatin1String("SaveFile")) {
        setError(tr("This file is unavailable or hidden by the current filter."));
    }
}

void Picker::branches(const QString& path)
{
    const auto ticket = ++m_branch;
    run(
        this, [path, hidden = m_folder.showHidden()] { return FolderModel::subfolders(path, hidden).mid(0, 60); },
        [this, ticket, path](const QStringList& items) {
            if (!m_done && ticket == m_branch) {
                emit subfolders(path, items);
            }
        });
}

void Picker::makeFolder(const QString& name)
{
    if (m_done || m_busy) {
        return;
    }
    if (!chooser::isName(QFile::encodeName(name))) {
        setError(tr("Enter a name without slashes."));
        return;
    }
    changed();
    setBusy(true);
    const auto here = m_folder.path();
    run(
        this,
        [here, name, key = m_folder.directoryId()] {
            const int parent = ::open(QFile::encodeName(here).constData(), O_DIRECTORY | O_PATH | O_CLOEXEC);
            if (parent < 0) {
                return false;
            }
            const bool ok = !key.isEmpty() && removal::directoryKey(removal::directoryObject(parent)) == key
                && newFolder(parent, name).identity.valid();
            ::close(parent);
            return ok && present(here, key);
        },
        [this, here, name](bool ok) {
            if (m_done) {
                return;
            }
            setBusy(false);
            if (ok) {
                go(QDir(here).filePath(name));
            } else {
                setError(tr("Could not create the folder. Check the name and permissions."));
                m_folder.reload();
            }
        });
}

void Picker::check(bool replacing)
{
    if (m_done || m_busy) {
        return;
    }
    // A watcher refresh can remove a nested search result while leaving
    // its basename in the editor. Do not silently switch to a namesake.
    // Losing part of an explicit choice must not turn a selected
    // subfolder into its parent, nor return an unrequested subset.
    if (m_folder.selectionCount() < m_chosenCount || (replacing && m_overwrite.isEmpty())
        || (!m_selectedSave.isEmpty() && !m_folder.selectedPaths().contains(m_selectedSave))) {
        setError(tr("The selection changed. Choose it again."));
        return;
    }
    // Save can start before the suggested file appears in the listing.
    // Its late highlight must not change this choice or revoke a pending
    // overwrite prompt. The worker checks the named destination itself.
    if (m_request["method"] == QLatin1String("SaveFile")) {
        m_addressFile.clear();
    }
    Selection input { m_folder.path(), m_folder.directoryId(), {}, m_request["method"].toString(),
        m_request["directory"].toBool(), m_name, m_request["files"].toArray(), replacing ? m_overwrite : QString(),
        replacing ? m_replaceKey : QString() };
    const auto rows = m_folder.selectedRows();
    for (const auto row : rows) {
        const auto path = m_folder.pathAt(row);
        input.items.append({ path, m_folder.listedIdentity(row), m_folder.isDirAt(row) });
    }
    changed();
    setBusy(true);
    run(
        this,
        [input] {
            auto result = input.decide();
            if (result.status == Decision::Chosen) {
                for (const auto& item : input.items) {
                    if (!item.current()) {
                        return Decision { Decision::Changed };
                    }
                }
                if (!present(input.directory, input.id)) {
                    return Decision { Decision::Changed };
                }
            }
            return result;
        },
        [this, revision = m_revision, items = input.items, version = m_folder.selectionVersion()](
            const Decision& result) {
            if (m_done) {
                return;
            }
            // Watcher edits, filtering and sorting can run while the worker
            // checks the selection. Only a change to the set of paths matters.
            bool current = revision == m_revision && items.size() == m_folder.selectionCount();
            if (current && !items.isEmpty() && version != m_folder.selectionVersion()) {
                const auto paths = m_folder.selectedPaths();
                const QSet<QString> selected(paths.cbegin(), paths.cend());
                for (const auto& item : items) {
                    if (!selected.contains(item.path)) {
                        current = false;
                        break;
                    }
                }
            }
            setBusy(false);
            switch (current ? result.status : Decision::Changed) {
            case Decision::Changed:
                setError(tr("The selection changed. Choose it again."));
                m_folder.reload();
                break;
            case Decision::CannotRead: setError(tr("This item cannot be opened.")); break;
            case Decision::CannotSave: setError(tr("Choose a writable folder and a valid name.")); break;
            case Decision::BadName: setError(tr("Enter a file name. Use Ctrl+L for a path.")); break;
            case Decision::Empty: setError(tr("Select a file to open.")); break;
            case Decision::Enter: go(result.target); break;
            case Decision::Overwrite:
                m_overwrite = result.target;
                m_replaceKey = result.key;
                emit confirmReplace(result.target);
                break;
            case Decision::Chosen: {
                const QJsonObject message { { "response", 0 }, { "paths", result.paths }, { "filter", m_filter },
                    { "choices", m_answers }, { "writable", m_writable } };
                if (chooser::encode(message).isEmpty()) {
                    setError(tr("The selection is too large. Choose fewer items."));
                    break;
                }
                m_done = true;
                emit finished(message);
                break;
            }
            }
        });
}

void Picker::accept()
{
    check(false);
}

void Picker::replace()
{
    check(true);
}

void Picker::cancel()
{
    if (!m_done) {
        m_done = true;
        emit finished({ { "response", 1 } });
    }
}

} // namespace vela::files
