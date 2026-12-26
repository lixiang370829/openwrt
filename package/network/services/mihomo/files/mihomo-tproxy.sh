#!/bin/sh

. /lib/functions.sh

DNS_BACKUP="/var/run/mihomo_dnsmasq.bak"

load_uci_config() {
	config_load mihomo
	config_get TPROXY_PORT config tproxy_port "7894"
	config_get DNS_PORT config dns_port "1053"
	config_get ROUTING_MARK config routing_mark "255"
	config_get TPROXY_MARK config tproxy_mark "1"
	config_get ROUTE_TABLE config route_table "100"
	config_get_bool PROXY_ROUTER config proxy_router 1
	config_get_bool HIJACK_DNS config hijack_dns 1
	config_get_bool BLOCK_QUIC config block_quic 0
	config_get LAN_IFACES config lan_ifaces "br-lan"
}

format_iface_set() {
	local out=""
	local iface
	for iface in $1; do
		if [ -n "$out" ]; then
			out="$out, \"$iface\""
		else
			out="\"$iface\""
		fi
	done
	echo "{ $out }"
}

setup_route() {
	ip rule del fwmark "$TPROXY_MARK" lookup "$ROUTE_TABLE" 2>/dev/null || true
	ip route flush table "$ROUTE_TABLE" 2>/dev/null || true

	ip rule add fwmark "$TPROXY_MARK" lookup "$ROUTE_TABLE" pref 100
	ip route add local 0.0.0.0/0 dev lo table "$ROUTE_TABLE"
}

teardown_route() {
	ip rule del fwmark "$TPROXY_MARK" lookup "$ROUTE_TABLE" 2>/dev/null || true
	ip route flush table "$ROUTE_TABLE" 2>/dev/null || true
}

setup_nft() {
	local lan_set
	lan_set="$(format_iface_set "$LAN_IFACES")"

	nft delete table inet mihomo 2>/dev/null || true

	{
		cat <<EOF
table inet mihomo {
	set reserved_ip {
		type ipv4_addr
		flags interval
		elements = {
			0.0.0.0/8,
			10.0.0.0/8,
			100.64.0.0/10,
			127.0.0.0/8,
			169.254.0.0/16,
			172.16.0.0/12,
			192.168.0.0/16,
			224.0.0.0/4,
			240.0.0.0/4
		}
	}
EOF

		if [ "$HIJACK_DNS" = "1" ]; then
			cat <<EOF

	chain dstnat {
		type nat hook prerouting priority dstnat; policy accept;
		meta nfproto ipv4 iifname != $lan_set return
		meta nfproto ipv4 fib daddr type { local, broadcast, multicast } return
		meta nfproto ipv4 meta l4proto { tcp, udp } th dport 53 redirect to :$DNS_PORT
	}
EOF
		fi

		cat <<EOF

	chain prerouting {
		type filter hook prerouting priority mangle; policy accept;
		meta nfproto != ipv4 return

		# 放行 mihomo 自身出站流量，防止回环
		meta mark $ROUTING_MARK return

		# 已建立的 TCP 透明代理连接直接放行并打标送往本地 socket
		meta l4proto tcp socket transparent 1 meta mark set $TPROXY_MARK accept

		# 路由器本机 output 链重路由到 lo 的流量送入 TProxy
		iifname "lo" meta mark $TPROXY_MARK meta l4proto { tcp, udp } tproxy ip to :$TPROXY_PORT accept

		# 仅代理来自 LAN 接口的流量
		iifname != $lan_set return
		meta l4proto != { tcp, udp } return

		# 放行目的为路由器本机/广播/组播的流量 (保护 SSH/LuCI/Web UI/DHCP/dnsmasq)
		fib daddr type { local, broadcast, multicast } return
EOF

		if [ "$HIJACK_DNS" = "1" ]; then
			cat <<EOF

		# 放行外部 DNS (53)，交给优先度更低的 dstnat 链重定向到 mihomo DNS ($DNS_PORT)
		meta l4proto { tcp, udp } th dport 53 return
EOF
		fi

		if [ "$BLOCK_QUIC" = "1" ]; then
			cat <<EOF

		# 可选：屏蔽 QUIC (UDP 443)，迫使浏览器回退 TCP 以降低单核 CPU 占用
		udp dport 443 reject
EOF
		fi

		cat <<EOF

		# 放行私有/保留网段 (注意：198.18.0.0/15 Fake-IP 不在其中，会进入代理)
		ip daddr @reserved_ip return

		# 其余公网及 Fake-IP 流量送入 mihomo TProxy
		meta l4proto { tcp, udp } tproxy ip to :$TPROXY_PORT meta mark set $TPROXY_MARK accept
	}
EOF

		if [ "$PROXY_ROUTER" = "1" ]; then
			cat <<EOF

	chain output {
		type route hook output priority mangle; policy accept;
		meta nfproto != ipv4 return

		# 必须放行 mihomo 自身流量，防止回环
		meta mark $ROUTING_MARK return
		meta l4proto != { tcp, udp } return

		# 放行 DHCP 防止 WAN 口续租受影响
		udp sport { 67, 68 } return
		udp dport { 67, 68 } return

		fib daddr type { local, broadcast, multicast } return
		ip daddr @reserved_ip return

		meta mark set $TPROXY_MARK
	}
EOF
		fi

		echo "}"
	} | nft -f -
}

teardown_nft() {
	nft delete table inet mihomo 2>/dev/null || true
}

setup_dns() {
	[ "$HIJACK_DNS" = "1" ] || return 0

	if [ ! -f "$DNS_BACKUP" ]; then
		local orig_noresolv orig_cachesize
		orig_noresolv="$(uci -q get dhcp.@dnsmasq[0].noresolv || echo "__UNSET__")"
		orig_cachesize="$(uci -q get dhcp.@dnsmasq[0].cachesize || echo "__UNSET__")"
		cat > "$DNS_BACKUP" <<EOF
ORIG_NORESOLV='$orig_noresolv'
ORIG_CACHESIZE='$orig_cachesize'
MANAGED_DNS_PORT='$DNS_PORT'
EOF
	fi

	uci set dhcp.@dnsmasq[0].noresolv='1'
	uci set dhcp.@dnsmasq[0].cachesize='0'
	uci del_list dhcp.@dnsmasq[0].server="127.0.0.1#${DNS_PORT}" 2>/dev/null || true
	uci add_list dhcp.@dnsmasq[0].server="127.0.0.1#${DNS_PORT}"
	uci commit dhcp
	/etc/init.d/dnsmasq reload >/dev/null 2>&1 || /etc/init.d/dnsmasq restart >/dev/null 2>&1 || true
}

teardown_dns() {
	local port="$DNS_PORT"
	local orig_noresolv="__UNSET__"
	local orig_cachesize="__UNSET__"

	if [ -f "$DNS_BACKUP" ]; then
		. "$DNS_BACKUP"
		port="${MANAGED_DNS_PORT:-$DNS_PORT}"
		orig_noresolv="${ORIG_NORESOLV:-__UNSET__}"
		orig_cachesize="${ORIG_CACHESIZE:-__UNSET__}"
		rm -f "$DNS_BACKUP"
	fi

	local cur_servers
	cur_servers="$(uci -q get dhcp.@dnsmasq[0].server || true)"
	case " $cur_servers " in
		*" 127.0.0.1#${port} "*)
			uci del_list dhcp.@dnsmasq[0].server="127.0.0.1#${port}" 2>/dev/null || true
			if [ "$orig_noresolv" = "__UNSET__" ]; then
				uci delete dhcp.@dnsmasq[0].noresolv 2>/dev/null || true
			else
				uci set dhcp.@dnsmasq[0].noresolv="$orig_noresolv"
			fi
			if [ "$orig_cachesize" = "__UNSET__" ]; then
				uci delete dhcp.@dnsmasq[0].cachesize 2>/dev/null || true
			else
				uci set dhcp.@dnsmasq[0].cachesize="$orig_cachesize"
			fi
			uci commit dhcp
			/etc/init.d/dnsmasq reload >/dev/null 2>&1 || /etc/init.d/dnsmasq restart >/dev/null 2>&1 || true
			;;
	esac
}

load_uci_config

case "$1" in
	start)
		setup_route
		setup_nft
		setup_dns
		logger -t mihomo "nftables TProxy (port $TPROXY_PORT, DNS $DNS_PORT) enabled"
		;;
	stop)
		teardown_nft
		teardown_route
		teardown_dns
		logger -t mihomo "nftables TProxy disabled and DNS restored"
		;;
	*)
		echo "Usage: $0 {start|stop}"
		exit 1
		;;
esac
