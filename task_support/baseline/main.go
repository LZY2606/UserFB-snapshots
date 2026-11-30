package main
import ("bytes"; "fmt"; "strings"; "github.com/grafov/m3u8")
func main() {
    encoded := "#EXTM3U\n#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"g\",NAME=\"French\",URI=\"audio.m3u8\"\n#EXT-X-STREAM-INF:BANDWIDTH=128000,AUDIO=\"g\"\nmedia.m3u8\n"
    first, kind, err := m3u8.DecodeFrom(strings.NewReader(encoded), true)
    if err != nil || kind != m3u8.MASTER { panic("first decode") }
    copied, _, err := m3u8.DecodeFrom(bytes.NewReader(first.Encode().Bytes()), true)
    if err != nil { panic(err) }
    variants := copied.(*m3u8.MasterPlaylist).Variants
    if len(variants) != 1 || variants[0].URI != "media.m3u8" || len(variants[0].Alternatives) == 0 || variants[0].Alternatives[0].URI != "audio.m3u8" { panic("master roundtrip") }
    fmt.Printf("HLS_BASELINE variant=%s alternatives=%d roundtrip=1\n", variants[0].URI, len(map[string]bool{variants[0].Alternatives[0].URI:true}))
}
