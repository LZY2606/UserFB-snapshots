package wiz

// DiskInfo is the disk-space preview. The requirement explicitly counts
// overwrite backups in the required space.
type DiskInfo struct {
	Root              string `json:"root"`
	TotalBytes        uint64 `json:"totalBytes"`
	AvailableBytes    uint64 `json:"availableBytes"`
	InstallBytes      int64  `json:"installBytes"`      // new payload + generated config bytes
	BackupBytes       int64  `json:"backupBytes"`       // original bytes kept for overwrites
	JournalReserve    int64  `json:"journalReserveBytes"`
	NeedBytes         int64  `json:"needBytes"`
	Sufficient        bool   `json:"sufficient"`
	AvailableHuman    string `json:"availableHuman"`
	NeedHuman         string `json:"needHuman"`
}

// PlanDisk computes the preview for a plan against the current target tree.
func PlanDisk(l *Layout, plan *Plan) *DiskInfo {
	d := &DiskInfo{Root: l.Root, JournalReserve: 128 * 1024}
	for _, st := range plan.Steps {
		if st == nil {
			continue
		}
		switch st.Kind {
		case KindWriteNew, KindOverwrite, KindConfig:
			d.InstallBytes += int64(len(st.Content))
			// If the destination already exists, its original bytes will be
			// copied into a backup -> count them too.
			if abs, err := l.TargetJoin(st.RelPath); err == nil {
				if info, err := osLstat(abs); err == nil && info.Mode().IsRegular() {
					d.BackupBytes += info.Size()
				} else if st.PreSize > 0 {
					d.BackupBytes += st.PreSize
				}
			} else if st.PreSize > 0 {
				d.BackupBytes += st.PreSize
			}
		case KindBackup:
			if st.PreSize > 0 {
				d.BackupBytes += st.PreSize
			}
		}
	}
	d.NeedBytes = d.InstallBytes + d.BackupBytes + d.JournalReserve
	if total, avail, err := DiskUsage(l.Root); err == nil {
		d.TotalBytes = total
		d.AvailableBytes = avail
		d.Sufficient = int64(avail) >= d.NeedBytes
	} else {
		// If usage cannot be queried, do not block the demo; the real writes
		// still surface ENOSPC as a step failure with rollback.
		d.Sufficient = true
	}
	d.AvailableHuman = HumanBytes(int64(d.AvailableBytes))
	d.NeedHuman = HumanBytes(d.NeedBytes)
	return d
}

// HumanBytes formats a byte count for the UI.
func HumanBytes(n int64) string {
	if n < 0 {
		return "0 B"
	}
	units := []string{"B", "KB", "MB", "GB", "TB"}
	v := float64(n)
	i := 0
	for v >= 1024 && i < len(units)-1 {
		v /= 1024
		i++
	}
	if i == 0 {
		return fmtInt(n) + " B"
	}
	return fmtFloat(v) + " " + units[i]
}

func fmtInt(n int64) string {
	if n == 0 {
		return "0"
	}
	neg := n < 0
	if neg {
		n = -n
	}
	var b [24]byte
	i := len(b)
	for n > 0 {
		i--
		b[i] = byte('0' + n%10)
		n /= 10
	}
	if neg {
		i--
		b[i] = '-'
	}
	return string(b[i:])
}

func fmtFloat(v float64) string {
	// One decimal place, trimmed.
	x := int64(v*10 + 0.5)
	whole := x / 10
	frac := x % 10
	if frac == 0 {
		return fmtInt(whole)
	}
	return fmtInt(whole) + "." + string(rune('0'+frac))
}
