#pragma once

#include <QHostAddress>

#include <algorithm>

namespace gloriosus {

/** @brief Whether an IP is in ordinary globally routable unicast address space. */
inline bool is_public_internet_address(const QHostAddress &address)
{
    const auto in_subnets = [&address](const auto &subnets) {
        return std::ranges::any_of(subnets, [&](const auto &subnet) { return address.isInSubnet(subnet); });
    };
    if (!address.scopeId().isEmpty())
        return false;
    if (address.protocol() == QAbstractSocket::IPv4Protocol) {
        static const auto excluded = [] {
            QList<QPair<QHostAddress, int>> subnets;
            for (const auto block : {"0.0.0.0/8", "10.0.0.0/8", "100.64.0.0/10", "127.0.0.0/8",
                    "169.254.0.0/16", "172.16.0.0/12", "192.0.0.0/24", "192.0.2.0/24",
                    "192.88.99.0/24", "192.168.0.0/16", "198.18.0.0/15", "198.51.100.0/24",
                    "203.0.113.0/24", "224.0.0.0/3"})
                subnets.push_back(QHostAddress::parseSubnet(QLatin1String(block)));
            return subnets;
        }();
        return !in_subnets(excluded);
    }
    if (address.protocol() == QAbstractSocket::IPv6Protocol) {
        static const QList<QPair<QHostAddress, int>> excluded{
            QHostAddress::parseSubnet("2001::/23"), QHostAddress::parseSubnet("2001:db8::/32"),
            QHostAddress::parseSubnet("2002::/16"), QHostAddress::parseSubnet("3fff::/20")
        };
        return address.isInSubnet(QHostAddress("2000::"), 3) && !in_subnets(excluded);
    }
    return false;
}

} // namespace gloriosus
