#define PT_RENAME_TEST
#include "../main.cpp"

namespace {
void require(bool ok, const char *message) {
    if (!ok) qFatal("%s", message);
}

void makeFile(const QString &path, const QByteArray &data) {
    QFile file(path);
    require(file.open(QIODevice::WriteOnly | QIODevice::NewOnly) && file.write(data) == data.size(), "create fixture");
}

QByteArray contents(const QString &path) {
    QFile file(path);
    require(file.open(QIODevice::ReadOnly), "missing renamed file");
    return file.readAll();
}

void nestedSwap(const QDir &dir) {
    const QString a = dir.filePath("A"), b = dir.filePath("B");
    require(dir.mkpath("A/sub") && dir.mkdir("B"), "create nested directories");
    makeFile(a + "/sub/x", "first");
    makeFile(a + "/sub/y", "second");
    makeFile(a + "/sub/skipped", "unchanged");
    makeFile(b + "/untouched", "other");
    const auto applied = executeBatchRename({{a, b}, {a + "/sub/x", a + "/sub/y"}, {b, a},
                                            {a + "/sub", a + "/next"}, {a + "/sub/y", a + "/sub/x"}},
                                            RenameDirection::Apply);
    require(applied.error.isEmpty() && contents(b + "/next/y") == "first" && contents(b + "/next/x") == "second",
            "nested swaps must follow the correct parent");
    require(renamedPath(a + "/sub/skipped", applied.changed) == b + "/next/skipped" &&
            renamedPath(a + "nnex/x", applied.changed) == a + "nnex/x", "map skipped items at component boundaries");
    const auto undone = executeBatchRename(applied.undo, RenameDirection::Undo);
    require(undone.error.isEmpty() && undone.undo.isEmpty() && contents(a + "/sub/x") == "first" &&
            contents(a + "/sub/y") == "second" && contents(b + "/untouched") == "other" &&
            renamedPath(b + "/next/skipped", undone.changed) == a + "/sub/skipped", "undo nested swaps");

    const QString link = dir.filePath("taken");
    require(QFile::link(dir.filePath("missing"), link), "create dangling link");
    const auto conflict = executeBatchRename({{a + "/sub/x", a + "/sub/y"}, {a + "/sub/y", a + "/sub/x"},
                                              {a, link}}, RenameDirection::Apply);
    require(!conflict.error.isEmpty() && conflict.changed.isEmpty() && QFileInfo(link).isSymLink() &&
            contents(a + "/sub/x") == "first" && contents(a + "/sub/y") == "second", "roll back completed swap without replacing link");
}

void failedParentRollback(QDir &dir) {
    const QString parent = dir.filePath("parent"), blocked = dir.filePath("blocked");
    require(dir.mkdir("parent"), "create parent");
    makeFile(parent + "/old", "ours");
    makeFile(blocked, "taken");
    const auto result = executeBatchRename({{parent, blocked}, {parent + "/old", parent + "/new"}},
        RenameDirection::Apply, [](const QString &from, const QString &to) {
            if (to.endsWith("/blocked")) {
                const QString outsider = QFileInfo(to).dir().filePath("parent");
                require(QDir().mkdir(outsider), "reoccupy original parent");
                makeFile(outsider + "/new", "external");
            }
            return renameNoReplace(from, to);
        });
    require(!result.error.isEmpty() && result.undo.size() == 1 && result.undo.front().second == parent &&
            contents(result.undo.front().first + "/old") == "ours" && contents(parent + "/new") == "external" &&
            contents(blocked) == "taken", "roll back child in stranded parent, not an unrelated replacement");
    require(dir.rename("parent", "external"), "release parent path");
    const auto retry = executeBatchRename(result.undo, RenameDirection::Undo);
    require(retry.error.isEmpty() && contents(parent + "/old") == "ours", "retry stranded parent from recovery record");
}

void failedUndoRollback(QDir &dir) {
    const QString oldDir = dir.filePath("source"), newDir = dir.filePath("renamed");
    require(dir.mkdir("source"), "create undo fixture");
    makeFile(oldDir + "/before", "original");
    const auto applied = executeBatchRename({{oldDir, newDir}, {oldDir + "/before", oldDir + "/after"}}, RenameDirection::Apply);
    require(applied.error.isEmpty(), "apply undo fixture");
    makeFile(newDir + "/before", "unrelated");
    const auto failed = executeBatchRename(applied.undo, RenameDirection::Undo,
        [](const QString &from, const QString &to) {
            if (to.endsWith("/before")) makeFile(QFileInfo(to).dir().filePath("after"), "also unrelated");
            return renameNoReplace(from, to);
        });
    const QString stranded = renamedPath(newDir + "/after", failed.changed);
    require(!failed.error.isEmpty() && failed.undo.size() == 2 && contents(stranded) == "original" &&
            contents(newDir + "/before") == "unrelated" && contents(newDir + "/after") == "also unrelated",
            "record stranded undo child under rolled-back parent without overwriting either name");
    require(dir.rename("renamed/before", "saved"), "release original file name");
    const auto recovered = executeBatchRename(failed.undo, RenameDirection::Undo);
    require(recovered.error.isEmpty() && contents(oldDir + "/before") == "original" &&
            contents(oldDir + "/after") == "also unrelated", "retry incomplete undo");
}
} // namespace

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    QTemporaryDir sandbox;
    require(sandbox.isValid(), "create sandbox");
    QDir dir(sandbox.path());
    nestedSwap(dir);
    failedParentRollback(dir);
    failedUndoRollback(dir);
}
