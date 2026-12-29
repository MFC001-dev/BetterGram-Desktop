"""Offline regression cases for the desktop branch. Requires GCC and Python 3."""
from pathlib import Path
import subprocess
import sys
import tempfile

src = Path(sys.argv[1]).resolve() / 'Telegram/SourceFiles'
sqlite = src / 'ayu/libs/sqlite'
db = (src / 'ayu/data/ayu_database.cpp').read_text()
history = (src / 'ayu/data/messages_storage.cpp').read_text()
filters = (src / 'ayu/features/filters/filters_cache_controller.cpp').read_text()


def section(text, begin, end):
    start = text.index(begin)
    return text[start:text.index(end, start)]


# Use the real schema, SQLite, ORM, transactions and archive logic.
# Only the UI-owned HistoryItem fields and message mapping are simulated.
batch_test = r"""
#include <cassert>
#include <chrono>
#include <iostream>
#include <mutex>
#include "ayu/data/ayu_database.h"
#include "ayu/libs/sqlite/sqlite_orm.h"
#define LOG(x) ((void)0)
template<class T> using not_null = T;
struct HistoryItem {
    int id;
    bool eligible;
    bool attachment = false;
    bool retained = false;
    int expiry = 0;
    bool media() const { return attachment; }
    int ttlDestroyAt() const { return expiry; }
    void applyTTL(int value) { expiry = value; }
    void setDeleted() { retained = true; }
};
bool isMessageSavable(HistoryItem *item) { return item->eligible; }
void Map(HistoryItem *item, DeletedMessage &m) {
    m.messageId = item->id;
    if (item->id) m.text = std::to_string(item->id);
}
namespace StorageTest {
using namespace sqlite_orm;
""" + section(db, 'std::mutex databaseMutex;', 'void MigrateToV1') + """
}
using StorageTest::storage;
using StorageTest::databaseMutex;
namespace AyuDatabase {
using namespace sqlite_orm;
""" + section(db, 'bool addDeletedMessage(', 'std::vector<DeletedMessage> getDeletedMessages(') + section(db, 'void removeDeletedMessages(', 'void clearDeletedMessages(') + section(db, 'bool purgeDeletedMessages(', '} // namespace AyuDatabase') + """
}
""" + section(history, 'void saveDeletedMessages(', 'std::vector<AyuMessageBase> getDeletedMessages(') + r"""
int main() {
    using namespace sqlite_orm;
    storage.sync_schema();
    storage.open_forever();
    storage.pragma.journal_mode(journal_mode::WAL);
    std::vector<HistoryItem> items;
    for (int i = 1; i <= 1024; ++i) items.push_back({i, true});
    for (bool batch : {false, true}) {
        storage.remove_all<DeletedMessage>();
        std::vector<HistoryItem*> pending;
        for (auto &item : items) pending.push_back(&item);
        auto start = std::chrono::steady_clock::now();
        if (batch) saveDeletedMessages(pending);
        else {
            for (auto *item : pending) {
                std::vector<HistoryItem*> single{item};
                saveDeletedMessages(single);
                assert(single.size() == 1 && single.front() == item);
            }
        }
        auto elapsed = std::chrono::steady_clock::now() - start;
        assert(pending.size() == items.size());
        for (const auto *item : pending) assert(!item->retained);
        auto rows = storage.get_all<DeletedMessage>(
            order_by(column<DeletedMessage>(&DeletedMessage::fakeId)));
        assert(rows.size() == items.size());
        for (size_t i = 0; i < rows.size(); ++i) {
            assert(rows[i].messageId == int(i+1));
            assert(rows[i].text == std::to_string(i+1));
        }
        std::cout << (batch ? "batch " : "single ") << rows.size() << " rows, "
            << std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count()
            << " ms" << std::endl;
    }
    std::vector<ID> ids;
    for (ID i = 1; i <= 700; ++i) ids.push_back(i);
    for (auto [user, dialog] : {std::pair{0, 1}, std::pair{1, 0}}) {
        DeletedMessage unrelated{};
        unrelated.userId = user;
        unrelated.dialogId = dialog;
        unrelated.messageId = ids.front();
        unrelated.text = "other archive";
        AyuDatabase::addDeletedMessage(unrelated);
    }
    const auto deleteStart = std::chrono::steady_clock::now();
    AyuDatabase::removeDeletedMessages(0, 0, ids);
    assert(storage.count<DeletedMessage>() == 326);
    const auto remaining = storage.get_all<DeletedMessage>(
        where(column<DeletedMessage>(&DeletedMessage::messageId) <= 700));
    assert(remaining.size() == 2);
    for (const auto &row : remaining) assert(row.userId || row.dialogId);
    AyuDatabase::removeDeletedMessages(0, 0, {});
    assert(storage.count<DeletedMessage>() == 326);
    std::cout << "PASS: removed 700 archived messages in "
        << std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - deleteStart).count()
        << " ms, other accounts and chats preserved" << std::endl;
    storage.remove_all<DeletedMessage>();
    HistoryItem empty{0,true}, skip{1,false}, saved{2,true}, image{8,true,true,false,42};
    std::vector<HistoryItem*> mixed{&skip,&empty,&saved,&image};
    saveDeletedMessages(mixed);
    assert((mixed == std::vector<HistoryItem*>{&skip, &saved}));
    assert(empty.retained && image.retained && image.expiry == 0);
    assert(!skip.retained && !saved.retained);
    assert(storage.count<DeletedMessage>() == 2);
    mixed = {&skip};
    saveDeletedMessages(mixed);
    assert(mixed.size() == 1);
    mixed.clear();
    saveDeletedMessages(mixed);
    sqlite3 *handle = nullptr;
    assert(sqlite3_open("./tdata/ayudata.db",&handle) == SQLITE_OK);
    assert(sqlite3_exec(handle, "CREATE TRIGGER reject_row BEFORE INSERT ON DeletedMessage "
        "WHEN NEW.messageId = 4 BEGIN SELECT RAISE(ABORT, 'test'); END;",
        nullptr,nullptr,nullptr)==SQLITE_OK);
    sqlite3_close(handle);
    HistoryItem a{3,true}, b{4,true}, c{5,true};
    mixed={&a,&b,&c};
    saveDeletedMessages(mixed);
    assert((mixed == std::vector<HistoryItem*>{&a, &c}));
    assert(!a.retained && b.retained && !c.retained);
    const auto rows = storage.get_all<DeletedMessage>(
        order_by(column<DeletedMessage>(&DeletedMessage::fakeId)));
    assert(rows.size() == 4 && rows[0].messageId == 2 && rows[1].messageId == 8
        && rows[2].messageId == 3 && rows[3].messageId == 5);
    std::cout << "PASS: archive acknowledgement, attachment retention, rollback and per-row fallback" << std::endl;

    DeletedMessage fresh{};
    fresh.messageId = 20;
    fresh.entityCreateDate = 100;
    assert(AyuDatabase::addDeletedMessage(fresh));
    EditedMessage edit{};
    storage.insert(edit);
    assert(AyuDatabase::purgeDeletedMessages(100));
    const auto retained = storage.get_all<DeletedMessage>();
    assert(retained.size() == 1 && retained.front().messageId == 20);
    assert(storage.count<EditedMessage>() == 1);
    std::cout << "PASS: archive cleanup preserves fresh rows and edited messages" << std::endl;
}
"""

filter_test = r"""
#include <array>
#include <cassert>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <unordered_set>
#include <vector>
using uint64 = unsigned long long;
using int64 = long long;
template<class T> using not_null = T;
struct Cache {};
struct PeerData {
    uint64 account;
    PeerData &session() { return *this; }
    uint64 uniqueId() { return account; }
    struct { uint64 value; } id;
};
struct History { PeerData *peer; };
struct HistoryItem {
    History *h;
    History *history() { return h; }
    struct { int64 bare; } id;
};
namespace Data { struct Group { std::vector<HistoryItem*> items; }; }
std::mutex cacheMutex, filteredMessagesMutex;
// Persistence is covered by the SQLite harness below; here it is a no-op.
void flushFilterCachePersistLocked() {}
""" + section(filters, 'std::shared_ptr<const Cache> cache;', 'std::shared_ptr<const Cache> buildCache()') + section(filters, 'std::optional<bool> isFiltered(', 'void invalidate(not_null') + r"""
int main() {
    PeerData one{1,{99}}, two{2,{99}};
    History first{&one}, second{&two};
    HistoryItem a{&first,{1}}, b{&second,{1}}, c{&first,{2}};
    cache = std::make_shared<Cache>();
    for (int i=1; i<=1000000; ++i) {
        a.id.bare=i;
        putFiltered(&a,nullptr,false,cache);
        assert(isFiltered(&a)==false);
    }
    assert(filteredMessages.empty() && !hasFilteredMessages(&one));
    a.id.bare=1;
    assert(!isFiltered(&a).has_value());
    putFiltered(&a,nullptr,false,cache);
    Data::Group group{{&a,&c}};
    putFiltered(&c,&group,true,cache);
    assert(isFiltered(&a)==true && isFiltered(&c)==true && !isFiltered(&b).has_value());
    assert(hasFilteredMessages(&one) && !hasFilteredMessages(&two));
    invalidateSingle(&a);
    invalidateSingle(&c);
    assert(!isFiltered(&a).has_value() && !hasFilteredMessages(&one));
    putFiltered(&a,nullptr,true,std::make_shared<Cache>());
    assert(!isFiltered(&a).has_value());
    std::cout << "PASS: 1000000 nonmatches, " << sizeof(nonMatches)
        << " bytes, edits, collisions, albums, stale writes, account isolation" << std::endl;
}
"""
with tempfile.TemporaryDirectory() as directory:
    root = Path(directory)
    (root / 'tdata').mkdir()
    def run(*cmd):
        subprocess.run(cmd, cwd=root, check=True)
    for name, code in [('filter', filter_test), ('batch', batch_test)]:
        (root / (name + '.cpp')).write_text(code)
        objects = []
        if name == 'batch':
            run('gcc', '-w', '-c', sqlite / 'sqlite3.c', '-o', 'sqlite.o')
            objects = ['sqlite.o', '-ldl', '-pthread']
        run('g++', '-std=c++23', '-I', src, name + '.cpp', *objects, '-o', name)
        run(root / name)
