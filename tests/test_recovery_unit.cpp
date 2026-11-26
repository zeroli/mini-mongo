#include <string>
#include <vector>

#include "check.hpp"
#include "mongo/db/operation_context.h"
#include "mongo/db/storage/write_unit_of_work.h"

using namespace mongo;

namespace {

void testCommitRunsHandlersInOrder() {
    OperationContext opCtx(std::make_unique<RecoveryUnit>());
    std::vector<std::string> events;
    {
        WriteUnitOfWork wuow(&opCtx);
        opCtx.recoveryUnit()->onCommit([&] { events.push_back("commit1"); });
        opCtx.recoveryUnit()->onRollback([&] { events.push_back("rollback1"); });
        opCtx.recoveryUnit()->onCommit([&] { events.push_back("commit2"); });
        wuow.commit();
    }
    CHECK(events == std::vector<std::string>({"commit1", "commit2"}));
    CHECK(!opCtx.recoveryUnit()->inUnitOfWork());
}

void testAbortRunsRollbacksInReverse() {
    OperationContext opCtx(std::make_unique<RecoveryUnit>());
    std::vector<std::string> events;
    {
        WriteUnitOfWork wuow(&opCtx);
        opCtx.recoveryUnit()->onRollback([&] { events.push_back("first"); });
        opCtx.recoveryUnit()->onCommit([&] { events.push_back("never"); });
        opCtx.recoveryUnit()->onRollback([&] { events.push_back("second"); });
        // No commit: the destructor aborts.
    }
    CHECK(events == std::vector<std::string>({"second", "first"}));
}

void testAbortOnException() {
    OperationContext opCtx(std::make_unique<RecoveryUnit>());
    int value = 0;
    try {
        WriteUnitOfWork wuow(&opCtx);
        value = 1;
        opCtx.recoveryUnit()->onRollback([&] { value = 0; });
        throw std::runtime_error("boom");
    } catch (const std::runtime_error&) {
    }
    CHECK_EQ(value, 0);
}

void testNestedUnitsOfWork() {
    OperationContext opCtx(std::make_unique<RecoveryUnit>());
    std::vector<std::string> events;
    {
        WriteUnitOfWork outer(&opCtx);
        {
            WriteUnitOfWork inner(&opCtx);
            opCtx.recoveryUnit()->onCommit([&] { events.push_back("inner"); });
            inner.commit();
            // The inner commit does not commit the storage transaction.
            CHECK(opCtx.recoveryUnit()->inUnitOfWork());
            CHECK(events.empty());
        }
        outer.commit();
    }
    CHECK(events == std::vector<std::string>({"inner"}));

    events.clear();
    {
        WriteUnitOfWork outer(&opCtx);
        {
            WriteUnitOfWork inner(&opCtx);
            opCtx.recoveryUnit()->onRollback([&] { events.push_back("inner rolled back"); });
            inner.commit();
        }
        // Outer aborts: work committed by the inner unit is undone too.
    }
    CHECK(events == std::vector<std::string>({"inner rolled back"}));
}

void testDestroyingRecoveryUnitAborts() {
    bool rolledBack = false;
    {
        RecoveryUnit recoveryUnit;
        recoveryUnit.beginUnitOfWork();
        recoveryUnit.onRollback([&] { rolledBack = true; });
    }
    CHECK(rolledBack);
}

} // namespace

int main() {
    testCommitRunsHandlersInOrder();
    testAbortRunsRollbacksInReverse();
    testAbortOnException();
    testNestedUnitsOfWork();
    testDestroyingRecoveryUnitAborts();
    return testing::report("recovery_unit");
}
