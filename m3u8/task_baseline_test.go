package m3u8
import ("strings"; "testing")
func TestPinnedHLSRoundtrip(t *testing.T) {
 const manifest = "#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-TARGETDURATION:4\n#EXT-X-MEDIA-SEQUENCE:10\n#EXTINF:4,\na.m4s\n#EXTINF:3,\nb.m4s\n"
 p, typ, err := DecodeFrom(strings.NewReader(manifest), true)
 if err != nil || typ != MEDIA { t.Fatalf("type=%v err=%v",typ,err) }
 media := p.(*MediaPlaylist)
 if media.Count() != 2 || !strings.Contains(media.Encode().String(), "b.m4s") { t.Fatal("lost segment") }
}
