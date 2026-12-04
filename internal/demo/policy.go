package demo

import (
	"errors"
	"fmt"
	"net/netip"
	"net/url"
	"strconv"
	"strings"
)

// NormalizeHost 仅做两种规范化：ASCII 域名转小写、去掉至多一个末尾点。
// 其他任何形式（非 ASCII、IP 字面量、数值型 IP 写法、多余末尾点、非法字符）一律拒绝。
func NormalizeHost(raw string) (string, error) {
	if raw == "" {
		return "", errors.New("主机名为空")
	}
	for i := 0; i < len(raw); i++ {
		if raw[i] > 127 {
			return "", fmt.Errorf("主机名含非 ASCII 字符: %q", raw)
		}
	}
	h := raw
	if strings.HasSuffix(h, ".") {
		h = h[:len(h)-1] // 只去一个末尾点
	}
	if h == "" || strings.HasSuffix(h, ".") {
		return "", fmt.Errorf("主机名末尾点形式非法: %q", raw)
	}
	if _, err := netip.ParseAddr(h); err == nil {
		return "", fmt.Errorf("不接受 IP 字面量作为主机名: %q", raw)
	}
	labels := strings.Split(h, ".")
	allNumeric := true
	for _, l := range labels {
		if l == "" || len(l) > 63 {
			return "", fmt.Errorf("域名标签非法: %q", raw)
		}
		for i := 0; i < len(l); i++ {
			ch := l[i]
			switch {
			case ch >= 'a' && ch <= 'z', ch >= 'A' && ch <= 'Z', ch >= '0' && ch <= '9', ch == '-':
			default:
				return "", fmt.Errorf("域名含非法字符: %q", raw)
			}
		}
		if !isDigits(l) {
			allNumeric = false
		}
	}
	if allNumeric {
		return "", fmt.Errorf("疑似数值型 IP 写法: %q", raw)
	}
	return strings.ToLower(h), nil
}

func isDigits(s string) bool {
	for i := 0; i < len(s); i++ {
		if s[i] < '0' || s[i] > '9' {
			return false
		}
	}
	return len(s) > 0
}

// Target 是经过完整校验的单一跳转目标。
type Target struct {
	URL    *url.URL
	Scheme string
	Host   string // 规范化后的完整主机名
	Port   int
}

// ParseTarget 校验 scheme、用户信息、主机名与端口。
func ParseTarget(raw string) (*Target, error) {
	u, err := url.Parse(raw)
	if err != nil {
		return nil, fmt.Errorf("URL 解析失败: %v", err)
	}
	if u.Scheme != "http" && u.Scheme != "https" {
		return nil, fmt.Errorf("仅允许 http/https，当前 scheme: %q", u.Scheme)
	}
	if u.User != nil {
		return nil, errors.New("不允许在 URL 中携带用户名密码")
	}
	host, err := NormalizeHost(u.Hostname())
	if err != nil {
		return nil, err
	}
	port := 80
	if u.Scheme == "https" {
		port = 443
	}
	if p := u.Port(); p != "" {
		n, err := strconv.Atoi(p)
		if err != nil || n != port {
			return nil, fmt.Errorf("端口仅允许 http:80、https:443，当前: %q", p)
		}
	}
	return &Target{URL: u, Scheme: u.Scheme, Host: host, Port: port}, nil
}

// Policy 是 SSRF 防护策略：主机白名单（精确匹配）+ 允许网段。
type Policy struct {
	AllowedHosts map[string]bool
	AllowedNets  []netip.Prefix
}

// WithHosts 返回替换了白名单的策略副本（主机名会先规范化）。
func (p *Policy) WithHosts(hosts []string) *Policy {
	set := map[string]bool{}
	for _, h := range hosts {
		if n, err := NormalizeHost(h); err == nil {
			set[n] = true
		}
	}
	return &Policy{AllowedHosts: set, AllowedNets: p.AllowedNets}
}

// CheckHost 按规范化后的完整名称精确匹配，不做任何后缀/包含匹配。
func (p *Policy) CheckHost(host string) error {
	if !p.AllowedHosts[host] {
		return fmt.Errorf("主机 %q 不在白名单（按规范化完整名称精确匹配，不接受后缀碰瓷）", host)
	}
	return nil
}

// CheckAddrs 要求解析得到的所有地址都属于允许网段。
func (p *Policy) CheckAddrs(addrs []netip.Addr) error {
	if len(addrs) == 0 {
		return errors.New("解析结果为空")
	}
	for _, a := range addrs {
		ok := false
		for _, n := range p.AllowedNets {
			if n.Contains(a) {
				ok = true
				break
			}
		}
		if !ok {
			return fmt.Errorf("解析地址 %s 不在允许网段内", a)
		}
	}
	return nil
}
