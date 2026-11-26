#pragma once

#include <memory>
#include <optional>
#include <string>

#include "mongo/base/status_with.h"
#include "mongo/db/matcher/expression.h"
#include "mongo/db/query/find_command.h"
#include "mongo/db/query/projection.h"
#include "mongo/db/query/sort_pattern.h"

namespace mongo {

// A find request with every part parsed and validated: the filter as a MatchExpression, the
// projection and the sort pattern. The query planner works on this form.
class CanonicalQuery {
public:
    static StatusWith<std::unique_ptr<CanonicalQuery>> canonicalize(FindCommandRequest request);

    const FindCommandRequest& request() const {
        return request_;
    }

    const NamespaceString& nss() const {
        return request_.nss;
    }

    const MatchExpression* root() const {
        return root_.get();
    }

    const std::optional<Projection>& projection() const {
        return projection_;
    }

    const SortPattern& sortPattern() const {
        return sort_;
    }

    // e.g. "ns=test.c filter={ a: { $gt: 1 } } sort={ a: -1 } proj={ a: 1 } skip=0 limit=5".
    std::string toString() const;

private:
    FindCommandRequest request_;
    std::unique_ptr<MatchExpression> root_;
    std::optional<Projection> projection_;
    SortPattern sort_;
};

} // namespace mongo
