#include "mongo/db/query/canonical_query.h"

#include "mongo/db/matcher/expression_parser.h"

namespace mongo {

StatusWith<std::unique_ptr<CanonicalQuery>> CanonicalQuery::canonicalize(FindCommandRequest request) {
    if (Status status = request.validate(); !status.isOK()) {
        return status;
    }
    auto query = std::make_unique<CanonicalQuery>();
    query->request_ = std::move(request);

    auto root = MatchExpressionParser::parse(query->request_.filter);
    if (!root.isOK()) {
        return root.getStatus();
    }
    query->root_ = std::move(root).getValue();

    if (!query->request_.projection.isEmpty()) {
        auto projection = Projection::parse(query->request_.projection);
        if (!projection.isOK()) {
            return projection.getStatus();
        }
        query->projection_ = std::move(projection).getValue();
    }

    auto sort = SortPattern::parse(query->request_.sort);
    if (!sort.isOK()) {
        return sort.getStatus();
    }
    query->sort_ = std::move(sort).getValue();
    return StatusWith<std::unique_ptr<CanonicalQuery>>(std::move(query));
}

std::string CanonicalQuery::toString() const {
    std::string out = "ns=" + request_.nss.ns() + " filter=" + root_->toString();
    if (!sort_.empty()) {
        out += " sort=" + request_.sort.toString();
    }
    if (projection_) {
        out += " proj=" + request_.projection.toString();
    }
    out += " skip=" + std::to_string(request_.skip);
    if (request_.limit) {
        out += " limit=" + std::to_string(*request_.limit);
    }
    return out;
}

} // namespace mongo
