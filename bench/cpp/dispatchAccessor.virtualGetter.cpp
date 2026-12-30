#include <cstdint>
#include <memory>
#include <vector>

class Account {
public:
    explicit Account(int64_t balance) : balance_(balance) {}
    virtual ~Account() = default;
    virtual int64_t balance() const { return balance_; }

private:
    int64_t balance_;
};

class Bonus : public Account {
public:
    using Account::Account;
    int64_t balance() const override { return Account::balance() + 5; }
};

int main()
{
    std::vector<std::unique_ptr<Account>> accounts;
    int64_t seed = 1;
    for (int64_t i = 1; i <= 1000; ++i) {
        seed = (seed * 16807) % 2147483647;
        if (seed % 2 == 0) {
            accounts.push_back(std::make_unique<Account>(i));
        }
        else {
            accounts.push_back(std::make_unique<Bonus>(i));
        }
    }
    int64_t total = 0;
    for (int64_t pass = 1; pass <= 100000; ++pass) {
        for (const auto& account : accounts) {
            total += account->balance();
        }
    }
    return static_cast<int>(total % 1000003);
}
