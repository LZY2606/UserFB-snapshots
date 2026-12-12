package osmpbf

import (
	"fmt"
	"time"

	"github.com/qedus/osmpbf/OSMPBF"
	"google.golang.org/protobuf/proto"
)

// Decoder for Blob with OSMData (PrimitiveBlock)
type dataDecoder struct {
	q []interface{}
}

func (dec *dataDecoder) Decode(blob *OSMPBF.Blob) ([]interface{}, error) {
	dec.q = make([]interface{}, 0, 8000) // typical PrimitiveBlock contains 8k OSM entities

	data, err := getData(blob)
	if err != nil {
		return nil, err
	}

	primitiveBlock := &OSMPBF.PrimitiveBlock{}
	if err := proto.Unmarshal(data, primitiveBlock); err != nil {
		return nil, fmt.Errorf("unmarshal PrimitiveBlock: %w", err)
	}

	if err := dec.parsePrimitiveBlock(primitiveBlock); err != nil {
		return nil, err
	}
	return dec.q, nil
}

func (dec *dataDecoder) parsePrimitiveBlock(pb *OSMPBF.PrimitiveBlock) error {
	for _, pg := range pb.GetPrimitivegroup() {
		if err := dec.parsePrimitiveGroup(pb, pg); err != nil {
			return err
		}
	}
	return nil
}

func (dec *dataDecoder) parsePrimitiveGroup(pb *OSMPBF.PrimitiveBlock, pg *OSMPBF.PrimitiveGroup) error {
	if err := dec.parseNodes(pb, pg.GetNodes()); err != nil {
		return err
	}
	if err := dec.parseDenseNodes(pb, pg.GetDense()); err != nil {
		return err
	}
	if err := dec.parseWays(pb, pg.GetWays()); err != nil {
		return err
	}
	return dec.parseRelations(pb, pg.GetRelations())
}

func (dec *dataDecoder) parseNodes(pb *OSMPBF.PrimitiveBlock, nodes []*OSMPBF.Node) error {
	st := pb.GetStringtable().GetS()
	granularity := int64(pb.GetGranularity())
	dateGranularity := int64(pb.GetDateGranularity())

	latOffset := pb.GetLatOffset()
	lonOffset := pb.GetLonOffset()

	for _, node := range nodes {
		id := node.GetId()
		lat := node.GetLat()
		lon := node.GetLon()

		latitude := 1e-9 * float64((latOffset + (granularity * lat)))
		longitude := 1e-9 * float64((lonOffset + (granularity * lon)))

		tags, err := extractTags(st, node.GetKeys(), node.GetVals())
		if err != nil {
			return fmt.Errorf("node %d: %w", id, err)
		}
		info, err := extractInfo(st, node.GetInfo(), dateGranularity)
		if err != nil {
			return fmt.Errorf("node %d: %w", id, err)
		}

		dec.q = append(dec.q, &Node{id, latitude, longitude, tags, info})
	}

	return nil
}

func (dec *dataDecoder) parseDenseNodes(pb *OSMPBF.PrimitiveBlock, dn *OSMPBF.DenseNodes) error {
	if dn == nil {
		return nil
	}

	st := pb.GetStringtable().GetS()
	granularity := int64(pb.GetGranularity())
	latOffset := pb.GetLatOffset()
	lonOffset := pb.GetLonOffset()
	dateGranularity := int64(pb.GetDateGranularity())
	ids := dn.GetId()
	lats := dn.GetLat()
	lons := dn.GetLon()
	di := dn.GetDenseinfo()

	// The three coordinate/id columns are parallel and must have one entry
	// per dense node. A mismatch is exactly the condition that used to make
	// the decoder index past the end of a slice and panic the process.
	if len(ids) != len(lats) || len(ids) != len(lons) {
		return fmt.Errorf("%w: DenseNodes id/lat/lon column lengths mismatch: ids=%d lat=%d lon=%d",
			errMalformedPBF, len(ids), len(lats), len(lons))
	}
	if di != nil {
		if err := validateDenseInfoColumns(di, len(ids)); err != nil {
			return err
		}
	}

	tu := tagUnpacker{st, dn.GetKeysVals(), 0}
	var id, lat, lon int64
	var state denseInfoState
	for index := range ids {
		id = ids[index] + id
		lat = lats[index] + lat
		lon = lons[index] + lon
		latitude := 1e-9 * float64((latOffset + (granularity * lat)))
		longitude := 1e-9 * float64((lonOffset + (granularity * lon)))
		tags, err := tu.next()
		if err != nil {
			return fmt.Errorf("dense node %d (index %d): %w", id, index, err)
		}
		info, err := extractDenseInfo(st, &state, di, index, dateGranularity)
		if err != nil {
			return fmt.Errorf("dense node %d (index %d): %w", id, index, err)
		}

		dec.q = append(dec.q, &Node{id, latitude, longitude, tags, info})
	}

	if tu.index != len(dn.GetKeysVals()) {
		return fmt.Errorf("%w: DenseNodes keys_vals consumed %d of %d entries for %d nodes",
			errMalformedPBF, tu.index, len(dn.GetKeysVals()), len(ids))
	}
	return nil
}

// validateDenseInfoColumns checks that every present DenseInfo column has one
// value per dense node. Columns that are entirely absent (length 0) are the
// normal "metadata omitted" encoding and are left to the per-field defaults.
func validateDenseInfoColumns(di *OSMPBF.DenseInfo, nodeCount int) error {
	columns := []struct {
		name string
		n    int
	}{
		{"version", len(di.GetVersion())},
		{"timestamp", len(di.GetTimestamp())},
		{"changeset", len(di.GetChangeset())},
		{"uid", len(di.GetUid())},
		{"user_sid", len(di.GetUserSid())},
		{"visible", len(di.GetVisible())},
	}
	for _, c := range columns {
		if c.n != 0 && c.n != nodeCount {
			return fmt.Errorf("%w: DenseInfo %s column has %d entries but DenseNodes has %d nodes",
				errMalformedPBF, c.name, c.n, nodeCount)
		}
	}
	return nil
}

func (dec *dataDecoder) parseWays(pb *OSMPBF.PrimitiveBlock, ways []*OSMPBF.Way) error {
	st := pb.GetStringtable().GetS()
	dateGranularity := int64(pb.GetDateGranularity())

	for _, way := range ways {
		id := way.GetId()

		tags, err := extractTags(st, way.GetKeys(), way.GetVals())
		if err != nil {
			return fmt.Errorf("way %d: %w", id, err)
		}

		refs := way.GetRefs()
		var nodeID int64
		nodeIDs := make([]int64, len(refs))
		for index := range refs {
			nodeID = refs[index] + nodeID // delta encoding
			nodeIDs[index] = nodeID
		}

		info, err := extractInfo(st, way.GetInfo(), dateGranularity)
		if err != nil {
			return fmt.Errorf("way %d: %w", id, err)
		}

		dec.q = append(dec.q, &Way{id, tags, nodeIDs, info})
	}
	return nil
}

// Make relation members from stringtable and three parallel arrays of IDs.
func extractMembers(stringTable []string, rel *OSMPBF.Relation) ([]Member, error) {
	memIDs := rel.GetMemids()
	types := rel.GetTypes()
	roleIDs := rel.GetRolesSid()

	if len(memIDs) != len(types) || len(memIDs) != len(roleIDs) {
		return nil, fmt.Errorf("%w: relation %d member arrays length mismatch: memids=%d types=%d roles_sid=%d",
			errMalformedPBF, rel.GetId(), len(memIDs), len(types), len(roleIDs))
	}

	var memID int64
	members := make([]Member, len(memIDs))
	for index := range memIDs {
		memID = memIDs[index] + memID // delta encoding

		var memType MemberType
		switch types[index] {
		case OSMPBF.Relation_NODE:
			memType = NodeType
		case OSMPBF.Relation_WAY:
			memType = WayType
		case OSMPBF.Relation_RELATION:
			memType = RelationType
		default:
			return nil, fmt.Errorf("%w: relation %d member %d has unknown member type %d",
				errMalformedPBF, rel.GetId(), index, types[index])
		}

		role, err := stringAt(stringTable, int64(roleIDs[index]), "relation role")
		if err != nil {
			return nil, fmt.Errorf("relation %d member %d: %w", rel.GetId(), index, err)
		}

		members[index] = Member{memID, memType, role}
	}

	return members, nil
}

func (dec *dataDecoder) parseRelations(pb *OSMPBF.PrimitiveBlock, relations []*OSMPBF.Relation) error {
	st := pb.GetStringtable().GetS()
	dateGranularity := int64(pb.GetDateGranularity())

	for _, rel := range relations {
		id := rel.GetId()
		tags, err := extractTags(st, rel.GetKeys(), rel.GetVals())
		if err != nil {
			return fmt.Errorf("relation %d: %w", id, err)
		}
		members, err := extractMembers(st, rel)
		if err != nil {
			return err
		}
		info, err := extractInfo(st, rel.GetInfo(), dateGranularity)
		if err != nil {
			return fmt.Errorf("relation %d: %w", id, err)
		}

		dec.q = append(dec.q, &Relation{id, tags, members, info})
	}
	return nil
}

func extractInfo(stringTable []string, i *OSMPBF.Info, dateGranularity int64) (Info, error) {
	info := Info{Visible: true}

	if i != nil {
		info.Version = i.GetVersion()

		millisec := time.Duration(i.GetTimestamp()*dateGranularity) * time.Millisecond
		info.Timestamp = time.Unix(0, millisec.Nanoseconds()).UTC()

		info.Changeset = i.GetChangeset()

		info.Uid = i.GetUid()

		user, err := stringAt(stringTable, int64(i.GetUserSid()), "info user")
		if err != nil {
			return Info{}, err
		}
		info.User = user

		if i.Visible != nil {
			info.Visible = i.GetVisible()
		}
	}

	return info, nil
}

type denseInfoState struct {
	timestamp int64
	changeset int64
	uid       int32
	userSid   int32
}

func extractDenseInfo(stringTable []string, state *denseInfoState, di *OSMPBF.DenseInfo, index int, dateGranularity int64) (Info, error) {
	info := Info{Visible: true}

	if di == nil {
		return info, nil
	}

	versions := di.GetVersion()
	if len(versions) > 0 {
		info.Version = versions[index]
	}

	timestamps := di.GetTimestamp()
	if len(timestamps) > 0 {
		state.timestamp = timestamps[index] + state.timestamp
		millisec := time.Duration(state.timestamp*dateGranularity) * time.Millisecond
		info.Timestamp = time.Unix(0, millisec.Nanoseconds()).UTC()
	}

	changesets := di.GetChangeset()
	if len(changesets) > 0 {
		state.changeset = changesets[index] + state.changeset
		info.Changeset = state.changeset
	}

	uids := di.GetUid()
	if len(uids) > 0 {
		state.uid = uids[index] + state.uid
		info.Uid = state.uid
	}

	usersids := di.GetUserSid()
	if len(usersids) > 0 {
		state.userSid = usersids[index] + state.userSid
		user, err := stringAt(stringTable, int64(state.userSid), "dense info user")
		if err != nil {
			return Info{}, err
		}
		info.User = user
	}

	visibleArray := di.GetVisible()
	if len(visibleArray) > 0 {
		info.Visible = visibleArray[index]
	}

	return info, nil
}
