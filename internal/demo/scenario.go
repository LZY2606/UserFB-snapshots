package demo

import "net/netip"

func mustPrefix(s string) netip.Prefix {
	p, err := netip.ParsePrefix(s)
	if err != nil {
		panic(err)
	}
	return p
}

func mustAddrs(ss ...string) []netip.Addr {
	out := make([]netip.Addr, 0, len(ss))
	for _, s := range ss {
		a, err := netip.ParseAddr(s)
		if err != nil {
			panic(err)
		}
		out = append(out, a)
	}
	return out
}

// DefaultPolicy 返回演示策略：白名单按规范化完整名称精确匹配，
// 允许网段为材料指定的 203.0.113.0/24 与 2001:db8:1::/48。
func DefaultPolicy() *Policy {
	return &Policy{
		AllowedHosts: map[string]bool{
			"cdn.example.test":     true,
			"pages.example.test":   true,
			"rebind.example.test":  true,
			"allowed.example.test": true,
			"secure.example.test":  true,
			"hop.example.test":     true,
			"tls.example.test":     true,
			"example.test":         true,
		},
		AllowedNets: []netip.Prefix{
			mustPrefix("203.0.113.0/24"),
			mustPrefix("2001:db8:1::/48"),
		},
	}
}

func static(status int, body string) func(string) Response {
	return func(string) Response { return Response{Status: status, Body: body} }
}

func redirect(location string) func(string) Response {
	return func(string) Response { return Response{Status: 302, Location: location} }
}

// NewDemoNet 构造本地模拟网络：模拟 DNS + 各 IP:port 上的模拟服务与证书。
func NewDemoNet() *SimNet {
	dns := NewSimDNS(map[string]Record{
		// 重绑定脚本：校验时解析到允许网段，若连接时重新解析则换到 127.0.0.1。
		"rebind.example.test":  {Validation: mustAddrs("203.0.113.10"), Later: mustAddrs("127.0.0.1")},
		"cdn.example.test":     {Validation: mustAddrs("203.0.113.11", "203.0.113.12", "2001:db8:1::10")},
		"pages.example.test":   {Validation: mustAddrs("203.0.113.20")},
		"allowed.example.test": {Validation: mustAddrs("203.0.113.40")},
		// 故意不在白名单内，且解析到禁止网段。
		"forbidden.internal":  {Validation: mustAddrs("127.0.0.1")},
		"secure.example.test": {Validation: mustAddrs("203.0.113.50")},
		"hop.example.test":    {Validation: mustAddrs("203.0.113.60")},
		"tls.example.test":    {Validation: mustAddrs("203.0.113.70")},
		"example.test":        {Validation: mustAddrs("203.0.113.80")},
	})

	cdn := static(200, "CDN 公开内容")
	services := map[string]*Service{
		// 校验时固定的地址：公开内容。
		"203.0.113.10:80": {Handle: static(200, "公开内容：来自校验时固定的 203.0.113.10")},
		// 重绑定脚本里“连接时换地址”的目标：内网机密，绝不应被取到。
		"127.0.0.1:80": {Handle: static(200, "INTERNAL SECRET：内网管理接口")},
		// 正常多地址服务。
		"203.0.113.11:80":     {Handle: cdn},
		"203.0.113.12:80":     {Handle: cdn},
		"[2001:db8:1::10]:80": {Handle: cdn},
		// 相对跳转：/start -> /final。
		"203.0.113.20:80": {Handle: func(path string) Response {
			switch path {
			case "/start":
				return Response{Status: 302, Location: "/final"}
			case "/final":
				return Response{Status: 200, Body: "相对跳转成功"}
			}
			return Response{Status: 404, Body: "not found"}
		}},
		// 白名单主机，但 /escape 会跳到禁止目标。
		"203.0.113.40:80": {Handle: func(path string) Response {
			if path == "/escape" {
				return Response{Status: 302, Location: "http://forbidden.internal/"}
			}
			return Response{Status: 200, Body: "allowed.example.test 正常内容"}
		}},
		// 正常 https 服务；/down 试图降级到 http。
		"203.0.113.50:443": {CertName: "secure.example.test", Handle: func(path string) Response {
			if path == "/down" {
				return Response{Status: 302, Location: "http://secure.example.test/"}
			}
			return Response{Status: 200, Body: "https 内容，证书与主机名一致"}
		}},
		// 跳转链 /0 -> /1 -> /2 -> /3 -> /4，第四个 Location 应被拒绝。
		"203.0.113.60:80": {Handle: func(path string) Response {
			switch path {
			case "/0":
				return Response{Status: 302, Location: "/1"}
			case "/1":
				return Response{Status: 302, Location: "/2"}
			case "/2":
				return Response{Status: 302, Location: "/3"}
			case "/3":
				return Response{Status: 302, Location: "/4"}
			case "/4":
				return Response{Status: 200, Body: "不应到达"}
			}
			return Response{Status: 404, Body: "not found"}
		}},
		// 证书签给固定 IP 而非主机名，模拟“用固定 IP 冒充证书名称”。
		"203.0.113.70:443": {CertName: "203.0.113.70", Handle: static(200, "不应到达")},
		// example.test：recovery 场景（https -> http 降级）与反例正对照。
		"203.0.113.80:80": {Handle: func(path string) Response {
			if path == "/b" {
				return Response{Status: 200, Body: "example.test 的 http 内容"}
			}
			return Response{Status: 404, Body: "not found"}
		}},
		"203.0.113.80:443": {CertName: "example.test", Handle: func(path string) Response {
			if path == "/a" {
				return Response{Status: 302, Location: "http://example.test/b"}
			}
			return Response{Status: 200, Body: "example.test 的 https 内容"}
		}},
	}
	return NewSimNet(dns, services)
}

// Scenario 是浏览器演示用的预设场景。
type Scenario struct {
	Label string `json:"label"`
	URL   string `json:"url"`
}

// Scenarios 返回全部演示场景（含正例与反例）。
func Scenarios() []Scenario {
	return []Scenario{
		{Label: "正常多地址（全部在允许网段，固定其一拨号）", URL: "http://cdn.example.test/"},
		{Label: "相对跳转（/start → /final）", URL: "http://pages.example.test/start"},
		{Label: "重绑定脚本：校验时安全、连接时换地址", URL: "http://rebind.example.test/"},
		{Label: "反例：白名单主机跳转到禁止目标", URL: "http://allowed.example.test/escape"},
		{Label: "反例：HTTPS 降级到 HTTP", URL: "https://example.test/a"},
		{Label: "反例：固定 IP 冒充证书名称", URL: "https://tls.example.test/"},
		{Label: "反例：跳转超过三次", URL: "http://hop.example.test/0"},
		{Label: "反例：后缀碰瓷白名单", URL: "http://example.test.evil/"},
	}
}
