// clictl 不依赖网络端口，直接驱动与服务器相同的 store 包执行一次
// 发布/校验场景并以 JSON 输出结果，供无法绑定端口的环境验证真实存储逻辑。
package main

import (
	"encoding/json"
	"fmt"
	"os"

	"penapp/internal/store"
)

func main() {
	s := store.New()
	out := map[string]any{}
	out["devices"] = s.Devices()

	v1, _ := s.Get("pen-a")
	out["penAVersionBefore"] = v1.Version

	v2, _ := s.Publish("pen-a", store.Draft{
		Curve: [][2]float64{{0, 0}, {0.5, 0.6}, {1, 1}},
		Press: 0.25, Release: 0.12,
	})
	out["penAVersionAfterValid"] = v2.Version

	_, errsCurve := s.Publish("pen-a", store.Draft{
		Curve: [][2]float64{{0, 0}, {0.5, 0.6}, {0.4, 0.7}, {1, 1}},
		Press: 0.3, Release: 0.1,
	})
	out["invalidCurveRejected"] = len(errsCurve) > 0

	_, errsThr := s.Publish("pen-a", store.Draft{
		Curve: [][2]float64{{0, 0}, {1, 1}},
		Press: 0.1, Release: 0.2,
	})
	out["invalidThresholdsRejected"] = len(errsThr) > 0

	_, errsUnknown := s.Publish("pen-z", store.Draft{
		Curve: [][2]float64{{0, 0}, {1, 1}},
		Press: 0.2, Release: 0.1,
	})
	out["unknownDeviceRejected"] = len(errsUnknown) > 0

	cur, _ := s.Get("pen-a")
	out["penAVersionFinal"] = cur.Version

	enc := json.NewEncoder(os.Stdout)
	enc.SetIndent("", "  ")
	if err := enc.Encode(out); err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
}
