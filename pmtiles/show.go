package pmtiles

import (
	"context"
	"encoding/json"
	"fmt"
	"net/url"
	"os"
	"strings"

	"io"
	"log"
)

// Show prints detailed information about an archive.
func Show(_ *log.Logger, output io.Writer, bucketURL string, key string, showHeaderJsonOnly bool, showMetadataOnly bool, showTilejson bool, publicURL string, showTile bool, z int, x int, y int) error {
	ctx := context.Background()

	bucketURL, key, err := NormalizeBucketKey(bucketURL, "", key)

	if err != nil {
		return err
	}

	bucket, err := OpenBucket(ctx, bucketURL, "")

	if err != nil {
		return fmt.Errorf("Failed to open bucket for %s, %w", bucketURL, err)
	}
	defer bucket.Close()

	if showTile {
		return renderTile(ctx, bucket, output, key, z, x, y)
	}
	return showMetadata(ctx, bucket, output, bucketURL, key, showHeaderJsonOnly, showMetadataOnly, showTilejson, publicURL)
}

// showMetadata handles the non-tile inspection commands.
func showMetadata(ctx context.Context, bucket Bucket, output io.Writer, bucketURL, key string, showHeaderJsonOnly, showMetadataOnly, showTilejson bool, publicURL string) error {
	r, err := bucket.NewRangeReader(ctx, key, 0, 16384)
	if err != nil {
		return fmt.Errorf("Failed to create range reader for %s, %w", key, err)
	}
	b, err := io.ReadAll(r)
	if err != nil {
		return fmt.Errorf("Failed to read %s, %w", key, err)
	}
	r.Close()

	header, err := DeserializeHeader(b)
	if err != nil {
		// check to see if it's a V2 file
		if len(b) >= 2 && string(b[0:2]) == "PM" {
			specVersion := b[2]
			return fmt.Errorf("PMTiles version %d detected; please use 'pmtiles convert' to upgrade to version 3", specVersion)
		}

		return fmt.Errorf("Failed to read %s, %w", key, err)
	}

	size, sizeErr := archiveSize(ctx, bucket, key)
	if sizeErr == nil {
		if err := ValidateHeader(header, size); err != nil {
			return fmt.Errorf("Failed to read %s, %w", key, err)
		}
	}

	metadataReader, err := bucket.NewRangeReader(ctx, key, int64(header.MetadataOffset), int64(header.MetadataLength))
	if err != nil {
		return fmt.Errorf("Failed to create range reader for %s, %w", key, err)
	}

	metadataBytes, err := DeserializeMetadataBytes(metadataReader, header.InternalCompression)
	if err != nil {
		return fmt.Errorf("Failed to read %s, %w", key, err)
	}

	if showMetadataOnly && showTilejson {
		return fmt.Errorf("cannot use more than one of --header-json, --metadata, and --tilejson together")
	}

	if showHeaderJsonOnly {
		fmt.Fprintln(output, headerToStringifiedJson(header))
	} else if showMetadataOnly {
		fmt.Fprintln(output, string(metadataBytes))
	} else if showTilejson {
		if publicURL == "" {
			// Using Fprintf instead of logger here, as this message should be written to Stderr in case
			// Stdout is being redirected.
			fmt.Fprintln(os.Stderr, "no --public-url specified; using placeholder tiles URL")
		}
		tilejsonBytes, err := CreateTileJSON(header, metadataBytes, publicURL)
		if err != nil {
			return fmt.Errorf("Failed to create tilejson for %s, %w", key, err)
		}
		fmt.Fprintln(output, string(tilejsonBytes))
	} else {
		fmt.Printf("pmtiles spec version: %d\n", header.SpecVersion)
		fmt.Printf("tile type: %s\n", tileTypeToString(header.TileType))
		fmt.Printf("bounds: (long: %f, lat: %f) (long: %f, lat: %f)\n", float64(header.MinLonE7)/10000000, float64(header.MinLatE7)/10000000, float64(header.MaxLonE7)/10000000, float64(header.MaxLatE7)/10000000)
		fmt.Printf("min zoom: %d\n", header.MinZoom)
		fmt.Printf("max zoom: %d\n", header.MaxZoom)
		fmt.Printf("center: (long: %f, lat: %f)\n", float64(header.CenterLonE7)/10000000, float64(header.CenterLatE7)/10000000)
		fmt.Printf("center zoom: %d\n", header.CenterZoom)
		fmt.Printf("addressed tiles count: %d\n", header.AddressedTilesCount)
		fmt.Printf("tile entries count: %d\n", header.TileEntriesCount)
		fmt.Printf("tile contents count: %d\n", header.TileContentsCount)
		fmt.Printf("clustered: %t\n", header.Clustered)
		internalCompression, _ := compressionToString(header.InternalCompression)
		fmt.Printf("internal compression: %s\n", internalCompression)
		tileCompression, _ := compressionToString(header.TileCompression)
		fmt.Printf("tile compression: %s\n", tileCompression)

		var metadataMap map[string]interface{}
		json.Unmarshal(metadataBytes, &metadataMap)
		for k, v := range metadataMap {
			switch v := v.(type) {
			case string:
				fmt.Println(k, v)
			default:
				fmt.Println(k, "<object, use --metadata to view full JSON metadata>")
			}
		}

		if strings.HasPrefix(bucketURL, "https://") {
			fmt.Println("web viewer: https://pmtiles.io/#url=" + url.QueryEscape(bucketURL+"/"+key))
		}
	}
	return nil
}

// showTile resolves a single tile through the validated TileFetcher. A tile
// that genuinely does not exist produces no output and no error; any
// corruption or I/O failure is returned as an error so the process exits
// non-zero instead of emitting nothing or wrong bytes.
func renderTile(ctx context.Context, bucket Bucket, output io.Writer, key string, z int, x int, y int) error {
	if z < 0 || x < 0 || y < 0 || z > 255 || x > int(^uint32(0)) || y > int(^uint32(0)) {
		return fmt.Errorf("invalid tile coordinates z=%d x=%d y=%d", z, x, y)
	}

	fetcher, err := NewTileFetcher(ctx, bucket, key)
	if err != nil {
		return err
	}

	data, found, err := fetcher.GetTile(uint8(z), uint32(x), uint32(y))
	if err != nil {
		return fmt.Errorf("failed to read tile %d/%d/%d: %w", z, x, y, err)
	}
	if !found {
		// Legitimate absence: keep the historical behavior of exit 0 with
		// no output.
		return nil
	}
	if _, err := output.Write(data); err != nil {
		return fmt.Errorf("failed to write tile %d/%d/%d: %w", z, x, y, err)
	}
	return nil
}
