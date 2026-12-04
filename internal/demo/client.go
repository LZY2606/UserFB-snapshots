package demo

import (
	"context"
	"fmt"
	"net"
	"net/url"
)

// MaxRedirects 是最多跟随的 Location 次数，第四个 Location 会被拒绝。
const MaxRedirects = 3

// Hop 记录一次跳转的完整校验过程，供浏览器逐跳展示。
type Hop struct {
	URL           string   `json:"url"`
	Host          string   `json:"host,omitempty"`
	Port          int      `json:"port,omitempty"`
	Resolved      []string `json:"resolved,omitempty"`
	Pinned        string   `json:"pinned,omitempty"`
	TLSServerName string   `json:"tlsServerName,omitempty"`
	TLSCertName   string   `json:"tlsCertName,omitempty"`
	Status        int      `json:"status,omitempty"`
	Location      string   `json:"location,omitempty"`
	Allowed       bool     `json:"allowed"`
	Reason        string   `json:"reason,omitempty"`
}

// Result 是一次受控 fetch 的完整结果。
type Result struct {
	OK         bool           `json:"ok"`
	FinalURL   string         `json:"finalUrl,omitempty"`
	Body       string         `json:"body,omitempty"`
	Error      string         `json:"error,omitempty"`
	Hops       []Hop          `json:"hops"`
	DNSLookups map[string]int `json:"dnsLookups"`
	Dialed     []string       `json:"dialed"`
}

// Fetch 执行一次受控 fetch：每一跳都重新校验目标主机、端口与解析地址，
// 固定其中一个地址拨号，拨号阶段不重新查 DNS；https 的 TLS 校验使用原目标主机名。
func Fetch(ctx context.Context, n *SimNet, pol *Policy, rawURL string) Result {
	res := Result{Hops: []Hop{}}
	current := rawURL
	prevScheme := ""
	redirects := 0
	for {
		hop := Hop{URL: current}
		t, err := ParseTarget(current)
		if err != nil {
			return fail(res, n, hop, err)
		}
		hop.Host, hop.Port = t.Host, t.Port
		if prevScheme == "https" && t.Scheme == "http" {
			return fail(res, n, hop, fmt.Errorf("禁止 HTTPS 降级到 HTTP: %s", current))
		}
		if err := pol.CheckHost(t.Host); err != nil {
			return fail(res, n, hop, err)
		}
		addrs, err := n.DNS.LookupIP(ctx, t.Host)
		if err != nil {
			return fail(res, n, hop, err)
		}
		for _, a := range addrs {
			hop.Resolved = append(hop.Resolved, a.String())
		}
		if err := pol.CheckAddrs(addrs); err != nil {
			return fail(res, n, hop, err)
		}
		// 所有地址都允许后，固定其中一个去拨号；拨号器只接受字面 IP。
		pinned := addrs[0]
		hop.Pinned = pinned.String()
		svc, err := n.Dial(ctx, net.JoinHostPort(pinned.String(), fmt.Sprintf("%d", t.Port)))
		if err != nil {
			return fail(res, n, hop, err)
		}
		if t.Scheme == "https" {
			// TLS 校验始终使用原目标主机名，绝不用固定 IP 冒充证书名称。
			hop.TLSServerName = t.Host
			hop.TLSCertName = svc.CertName
			if svc.CertName != t.Host {
				return fail(res, n, hop, fmt.Errorf("证书名称 %q 与目标主机 %q 不符（不允许用固定 IP 冒充证书名称）", svc.CertName, t.Host))
			}
		}
		path := t.URL.EscapedPath()
		if path == "" {
			path = "/"
		}
		if t.URL.RawQuery != "" {
			path += "?" + t.URL.RawQuery
		}
		resp := svc.Handle(path)
		hop.Status = resp.Status
		hop.Allowed = true
		if resp.Status >= 300 && resp.Status < 400 && resp.Location != "" {
			hop.Location = resp.Location
			res.Hops = append(res.Hops, hop)
			if redirects >= MaxRedirects {
				res.Error = fmt.Sprintf("超过最大跳转次数 %d，第四个 Location 被拒绝", MaxRedirects)
				return finish(res, n)
			}
			redirects++
			loc, err := url.Parse(resp.Location)
			if err != nil {
				res.Error = fmt.Sprintf("Location 解析失败: %v", err)
				return finish(res, n)
			}
			// 相对跳转基于当前 URL 解析，下一跳会重新完整校验。
			current = t.URL.ResolveReference(loc).String()
			prevScheme = t.Scheme
			continue
		}
		res.Hops = append(res.Hops, hop)
		res.OK = true
		res.FinalURL = current
		res.Body = resp.Body
		return finish(res, n)
	}
}

func fail(res Result, n *SimNet, hop Hop, err error) Result {
	hop.Allowed = false
	hop.Reason = err.Error()
	res.Hops = append(res.Hops, hop)
	res.Error = err.Error()
	return finish(res, n)
}

func finish(res Result, n *SimNet) Result {
	res.DNSLookups = n.DNS.LookupCounts()
	res.Dialed = n.Dialed()
	return res
}
