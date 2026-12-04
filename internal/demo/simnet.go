package demo

import (
	"context"
	"fmt"
	"net"
	"net/netip"
	"sync"
)

// Record 是一条模拟 DNS 记录。Validation 是校验阶段解析到的地址；
// Later 是此后若再次解析会得到的结果，用于演示“校验时安全、连接时换地址”的重绑定脚本。
type Record struct {
	Validation []netip.Addr
	Later      []netip.Addr
}

// SimDNS 是本地模拟 DNS，不访问公网，并统计每个主机的查询次数。
type SimDNS struct {
	mu      sync.Mutex
	records map[string]Record
	lookups map[string]int
}

func NewSimDNS(records map[string]Record) *SimDNS {
	return &SimDNS{records: records, lookups: map[string]int{}}
}

func (d *SimDNS) LookupIP(_ context.Context, host string) ([]netip.Addr, error) {
	d.mu.Lock()
	defer d.mu.Unlock()
	d.lookups[host]++
	rec, ok := d.records[host]
	if !ok {
		return nil, fmt.Errorf("模拟 DNS 无此主机记录: %s", host)
	}
	if d.lookups[host] > 1 && len(rec.Later) > 0 {
		return append([]netip.Addr(nil), rec.Later...), nil
	}
	return append([]netip.Addr(nil), rec.Validation...), nil
}

// LookupCounts 返回每个主机被查询的次数（用于验证拨号阶段没有重新查 DNS）。
func (d *SimDNS) LookupCounts() map[string]int {
	d.mu.Lock()
	defer d.mu.Unlock()
	out := make(map[string]int, len(d.lookups))
	for k, v := range d.lookups {
		out[k] = v
	}
	return out
}

// Response 是模拟服务返回的响应。
type Response struct {
	Status   int
	Location string
	Body     string
}

// Service 是模拟网络中的一个服务。CertName 是 https 服务在握手中出示的证书名称。
type Service struct {
	CertName string
	Handle   func(path string) Response
}

// SimNet 是本地模拟网络：按 "IP:port" 提供服务和模拟 TLS 证书，不访问公网。
type SimNet struct {
	DNS *SimDNS

	mu       sync.Mutex
	services map[string]*Service
	dialed   []string
}

func NewSimNet(dns *SimDNS, services map[string]*Service) *SimNet {
	return &SimNet{DNS: dns, services: services}
}

// Dial 只接受 "IP:port" 形式的字面地址。若传入主机名则直接报错——
// 拨号阶段绝不解析 DNS，这是防重绑定的关键不变量。
func (n *SimNet) Dial(_ context.Context, addr string) (*Service, error) {
	host, _, err := net.SplitHostPort(addr)
	if err != nil {
		return nil, fmt.Errorf("拨号地址格式非法: %v", err)
	}
	if _, err := netip.ParseAddr(host); err != nil {
		return nil, fmt.Errorf("拨号器只接受固定 IP，拒绝按主机名 %q 拨号（禁止拨号阶段重新解析 DNS）", host)
	}
	n.mu.Lock()
	defer n.mu.Unlock()
	svc, ok := n.services[addr]
	if !ok {
		return nil, fmt.Errorf("模拟网络中 %s 不可达", addr)
	}
	n.dialed = append(n.dialed, addr)
	return svc, nil
}

// Dialed 返回实际拨号记录（按顺序）。
func (n *SimNet) Dialed() []string {
	n.mu.Lock()
	defer n.mu.Unlock()
	return append([]string{}, n.dialed...)
}
