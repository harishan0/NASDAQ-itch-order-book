#include "itch/reference_book.hpp"

#include <iostream>
#include <limits>
#include <source_location>
#include <string_view>

namespace {

using namespace itch;

void check(bool condition, std::source_location where = std::source_location::current()) {
    if (!condition) {
        throw std::runtime_error(std::string(where.file_name()) + ":" + std::to_string(where.line()));
    }
}

void apply(ReferenceBook& book, const Mutation& mutation) {
    book.apply(mutation);
    book.validate();
}

void reject(ReferenceBook& book, const Mutation& mutation, std::string_view expected) {
    const auto orders = book.orders();
    try {
        book.apply(mutation);
        throw std::logic_error("invalid mutation accepted");
    } catch (const std::runtime_error& error) {
        check(std::string_view(error.what()) == expected);
    }
    check(book.orders() == orders);
    book.validate();
}

void updates_and_queries() {
    ReferenceBook book;
    book.validate();
    check(!book.best(Side::bid) && !book.best(Side::ask));
    check(book.depth(Side::ask, 4).empty());

    apply(book, Add{10, Side::bid, 995'000, 100});
    apply(book, Add{3, Side::bid, 996'000, 60});
    apply(book, Add{5, Side::bid, 996'000, 40});
    apply(book, Add{20, Side::ask, 998'000, 30});
    apply(book, Add{7, Side::ask, 997'000, 75});
    check(book.depth(Side::bid, 3) == std::vector<Level>{{996'000, 100}, {995'000, 100}});
    check(book.depth(Side::ask, 3) == std::vector<Level>{{997'000, 75}, {998'000, 30}});
    check(book.depth(Side::ask, 1) == std::vector<Level>{{997'000, 75}});
    check(book.depth(Side::ask, 0).empty());
    check(book.order_count() == 5);
    check(book.orders() == std::vector<OrderState>{
        {3, Side::bid, 996'000, 60}, {5, Side::bid, 996'000, 40},
        {7, Side::ask, 997'000, 75}, {10, Side::bid, 995'000, 100},
        {20, Side::ask, 998'000, 30},
    });

    apply(book, Reduce{3, 21});
    check(book.best(Side::bid) == Level{996'000, 79});
    apply(book, Reduce{3, 39});
    check(book.best(Side::bid) == Level{996'000, 40});
    check(book.order_count() == 4);
    reject(book, Delete{3}, "unknown order 3");

    apply(book, Replace{5, 9, 996'000, 25});
    check(book.best(Side::bid) == Level{996'000, 25});
    apply(book, Replace{9, 11, 995'000, 12});
    check(book.depth(Side::bid, 3) == std::vector<Level>{{995'000, 112}});
    apply(book, Replace{7, 8, 999'000, 50});
    check(book.depth(Side::ask, 3) == std::vector<Level>{{998'000, 30}, {999'000, 50}});
    apply(book, Delete{20});
    check(book.best(Side::ask) == Level{999'000, 50});
    apply(book, Delete{8});
    check(!book.best(Side::ask));
    apply(book, Delete{11});
    check(book.best(Side::bid) == Level{995'000, 100});
    apply(book, Reduce{10, 100});
    check(!book.best(Side::bid) && book.order_count() == 0);
}

void invalid_quantities_and_references() {
    ReferenceBook book;
    constexpr Quantity max = std::numeric_limits<Quantity>::max();
    apply(book, Add{1, Side::bid, 100, max - 9});
    apply(book, Add{2, Side::bid, 100, 9});
    apply(book, Add{3, Side::bid, 99, 1});
    check(book.best(Side::bid) == Level{100, max});

    reject(book, Add{1, Side::ask, 100, 9}, "duplicate live order 1");
    reject(book, Add{4, Side::ask, 100, 0}, "zero quantity for new order 4");
    reject(book, Add{4, Side::bid, 100, 1}, "displayed quantity overflow for order 4");
    reject(book, Reduce{4, 1}, "unknown order 4");
    reject(book, Reduce{2, 0}, "invalid reduction for order 2");
    reject(book, Reduce{2, 10}, "invalid reduction for order 2");
    reject(book, Replace{4, 5, 98, 1}, "unknown order 4");
    reject(book, Replace{2, 3, 98, 1}, "duplicate live order 3");
    reject(book, Replace{2, 2, 98, 1}, "duplicate live order 2");
    reject(book, Replace{2, 4, 98, 0}, "zero quantity for replacement order 4");
    reject(book, Replace{2, 4, 100, 10}, "displayed quantity overflow for order 4");
    reject(book, Replace{3, 4, 100, 1}, "displayed quantity overflow for order 4");

    apply(book, Replace{2, 4, 100, 9});
    check(book.best(Side::bid) == Level{100, max});
    apply(book, Add{5, Side::ask, 100, max});
    check(book.best(Side::ask) == Level{100, max});
}

}  // namespace

int main() {
    try {
        updates_and_queries();
        invalid_quantities_and_references();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
