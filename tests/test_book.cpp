// Matching-correctness tests. No framework: each check prints and aborts on
// failure with a nonzero exit code so CTest picks it up. The same test body is
// run against every book implementation via a template, so the optimized book
// is held to exactly the same semantics as the baseline.

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "array_book.hpp"
#include "naive_book.hpp"
#include "order.hpp"

using namespace lob;

static int g_failures = 0;

#define CHECK(cond)                                                       \
    do {                                                                  \
        if (!(cond)) {                                                    \
            std::printf("  FAIL: %s (line %d)\n", #cond, __LINE__);       \
            ++g_failures;                                                 \
        }                                                                 \
    } while (0)

namespace {

template <class Book>
std::vector<Fill> run(Book& book, const std::vector<Command>& cmds) {
    std::vector<Fill> fills;
    for (const auto& c : cmds) {
        book.process(c, [&](const Fill& f) { fills.push_back(f); });
    }
    return fills;
}

Command add(Side s, Price px, Quantity q, OrderId id) {
    return Command{OpType::Add, s, px, q, id};
}
Command mkt(Side s, Quantity q, OrderId id) {
    return Command{OpType::Market, s, 0, q, id};
}
Command cxl(OrderId id) { return Command{OpType::Cancel, Side::Buy, 0, 0, id}; }
Command mod(Price px, Quantity q, OrderId id) {
    return Command{OpType::Modify, Side::Buy, px, q, id};
}

template <class Book>
void test_simple_cross(const char* name) {
    std::printf("[%s] simple cross with price improvement\n", name);
    Book book;
    // Rest an ask at 101 for 5, then a buy limit at 102 for 3.
    auto fills = run(book, {add(Side::Sell, 101, 5, 1), add(Side::Buy, 102, 3, 2)});
    CHECK(fills.size() == 1);
    CHECK(fills[0].maker_id == 1);
    CHECK(fills[0].taker_id == 2);
    CHECK(fills[0].price == 101);  // trades at the resting price, not the limit
    CHECK(fills[0].qty == 3);
    CHECK(book.resting_count() == 1);  // 2 left on the ask
}

template <class Book>
void test_price_time_priority(const char* name) {
    std::printf("[%s] price-time (FIFO) priority\n", name);
    Book book;
    auto fills = run(book, {add(Side::Sell, 101, 5, 1), add(Side::Sell, 101, 3, 2),
                            add(Side::Buy, 101, 6, 3)});
    CHECK(fills.size() == 2);
    CHECK(fills[0].maker_id == 1 && fills[0].qty == 5);  // earliest first
    CHECK(fills[1].maker_id == 2 && fills[1].qty == 1);  // partial on the newer
    CHECK(book.resting_count() == 1);
}

template <class Book>
void test_rest_then_hit(const char* name) {
    std::printf("[%s] unmatched order rests, later order hits it\n", name);
    Book book;
    auto fills = run(book, {add(Side::Buy, 100, 5, 1), add(Side::Sell, 100, 2, 2)});
    CHECK(fills.size() == 1);
    CHECK(fills[0].maker_id == 1 && fills[0].taker_id == 2);
    CHECK(fills[0].price == 100 && fills[0].qty == 2);
}

template <class Book>
void test_cancel(const char* name) {
    std::printf("[%s] cancel removes resting liquidity\n", name);
    Book book;
    auto fills = run(book, {add(Side::Sell, 101, 5, 1), cxl(1), add(Side::Buy, 101, 5, 2)});
    CHECK(fills.empty());               // nothing to trade against after cancel
    CHECK(book.resting_count() == 1);   // the buy rests, unmatched
}

template <class Book>
void test_market_sweep(const char* name) {
    std::printf("[%s] market order sweeps multiple levels\n", name);
    Book book;
    auto fills = run(book, {add(Side::Sell, 101, 2, 1), add(Side::Sell, 102, 2, 2),
                            add(Side::Sell, 103, 2, 3), mkt(Side::Buy, 5, 4)});
    CHECK(fills.size() == 3);
    CHECK(fills[0].price == 101 && fills[0].qty == 2);
    CHECK(fills[1].price == 102 && fills[1].qty == 2);
    CHECK(fills[2].price == 103 && fills[2].qty == 1);  // partial on the top level
}

template <class Book>
void test_modify_reduce_keeps_priority(const char* name) {
    std::printf("[%s] modify: pure size reduction keeps FIFO priority\n", name);
    Book book;
    // Two asks at 101; shrink the first, then hit the level.
    auto fills = run(book, {add(Side::Sell, 101, 5, 1), add(Side::Sell, 101, 3, 2),
                            mod(101, 2, 1), add(Side::Buy, 101, 3, 3)});
    CHECK(fills.size() == 2);
    CHECK(fills[0].maker_id == 1 && fills[0].qty == 2);  // still first, now size 2
    CHECK(fills[1].maker_id == 2 && fills[1].qty == 1);
}

template <class Book>
void test_modify_reprice_requeues(const char* name) {
    std::printf("[%s] modify: reprice re-queues at the new level\n", name);
    Book book;
    // Move order 1 from 101 up to 103; order 2 at 102 becomes the best ask.
    auto fills = run(book, {add(Side::Sell, 101, 5, 1), add(Side::Sell, 102, 5, 2),
                            mod(103, 5, 1), add(Side::Buy, 102, 5, 3)});
    CHECK(fills.size() == 1);
    CHECK(fills[0].maker_id == 2);  // 1 is now at 103, out of the way
    CHECK(book.resting_count() == 1);
}

template <class Book>
void test_modify_into_cross(const char* name) {
    std::printf("[%s] modify: repricing into a cross trades immediately\n", name);
    Book book;
    auto fills = run(book, {add(Side::Buy, 100, 5, 1), add(Side::Sell, 105, 5, 2),
                            mod(100, 5, 2)});
    CHECK(fills.size() == 1);
    CHECK(fills[0].maker_id == 1 && fills[0].taker_id == 2);
    CHECK(fills[0].price == 100 && fills[0].qty == 5);
}

template <class Book>
void test_modify_unknown_noop(const char* name) {
    std::printf("[%s] modify: unknown id is a no-op\n", name);
    Book book;
    auto fills = run(book, {add(Side::Sell, 101, 5, 1), mod(101, 3, 999)});
    CHECK(fills.empty());
    CHECK(book.resting_count() == 1);
}

template <class Book>
void test_depth_and_imbalance(const char* name) {
    std::printf("[%s] depth aggregation + imbalance\n", name);
    Book book;
    run(book, {add(Side::Buy, 100, 4, 1), add(Side::Buy, 100, 6, 2),
               add(Side::Buy, 99, 5, 3), add(Side::Sell, 102, 3, 4)});
    auto bids = book.depth(Side::Buy, 5);
    CHECK(bids.size() == 2);
    CHECK(bids[0].first == 100 && bids[0].second == 10);  // 4 + 6 aggregated
    CHECK(bids[1].first == 99 && bids[1].second == 5);
    auto asks = book.depth(Side::Sell, 5);
    CHECK(asks.size() == 1 && asks[0].first == 102 && asks[0].second == 3);
    // bid_vol = 15, ask_vol = 3 -> (15-3)/18 = 0.667
    const double imb = book.imbalance(5);
    CHECK(imb > 0.66 && imb < 0.67);
}

template <class Book>
void run_all(const char* name) {
    test_simple_cross<Book>(name);
    test_price_time_priority<Book>(name);
    test_rest_then_hit<Book>(name);
    test_cancel<Book>(name);
    test_market_sweep<Book>(name);
    test_modify_reduce_keeps_priority<Book>(name);
    test_modify_reprice_requeues<Book>(name);
    test_modify_into_cross<Book>(name);
    test_modify_unknown_noop<Book>(name);
    test_depth_and_imbalance<Book>(name);
}

}  // namespace

int main() {
    run_all<NaiveBook>("NaiveBook");
    run_all<ArrayBook>("ArrayBook");
    if (g_failures == 0) {
        std::printf("\nAll checks passed.\n");
        return 0;
    }
    std::printf("\n%d check(s) failed.\n", g_failures);
    return 1;
}
