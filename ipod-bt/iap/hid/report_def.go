package hid

import (
	"errors"
	"fmt"
)

// ReportDir is the report direction
type ReportDir uint8

const (
	// Device to host (ipod->accessory)
	ReportDirAccIn ReportDir = 0
	// Host to device (accessory->ipod)
	ReportDirAccOut ReportDir = 1
)

// ReportDef represents a hid report type from the descriptor
type ReportDef struct {
	// id
	ID int
	// lenth of the report not including the id.
	Len int
	// direction
	Dir ReportDir
}

// MaxPayload returns the maximum payload that a report can fit
func (def ReportDef) MaxPayload() int {
	return def.Len - 1
}

// ReportDefs is a collection of ReportDef
type ReportDefs []ReportDef

// FullSpeedDefs are the reports at 12 Mbit/s
var FullSpeedDefs = ReportDefs{
	ReportDef{ID: 0x01, Len: 12, Dir: ReportDirAccIn},
	ReportDef{ID: 0x02, Len: 14, Dir: ReportDirAccIn},
	ReportDef{ID: 0x03, Len: 20, Dir: ReportDirAccIn},
	ReportDef{ID: 0x04, Len: 63, Dir: ReportDirAccIn},

	ReportDef{ID: 0x05, Len: 8, Dir: ReportDirAccOut},
	ReportDef{ID: 0x06, Len: 10, Dir: ReportDirAccOut},
	ReportDef{ID: 0x07, Len: 14, Dir: ReportDirAccOut},
	ReportDef{ID: 0x08, Len: 20, Dir: ReportDirAccOut},
	ReportDef{ID: 0x09, Len: 63, Dir: ReportDirAccOut},
}

// HighSpeedDefs are the reports at 480 Mbit/s, as read from an iPod classic
var HighSpeedDefs = ReportDefs{
	ReportDef{ID: 0x01, Len: 5, Dir: ReportDirAccIn},
	ReportDef{ID: 0x02, Len: 9, Dir: ReportDirAccIn},
	ReportDef{ID: 0x03, Len: 13, Dir: ReportDirAccIn},
	ReportDef{ID: 0x04, Len: 17, Dir: ReportDirAccIn},
	ReportDef{ID: 0x05, Len: 25, Dir: ReportDirAccIn},
	ReportDef{ID: 0x06, Len: 49, Dir: ReportDirAccIn},
	ReportDef{ID: 0x07, Len: 95, Dir: ReportDirAccIn},
	ReportDef{ID: 0x08, Len: 193, Dir: ReportDirAccIn},
	ReportDef{ID: 0x09, Len: 257, Dir: ReportDirAccIn},
	ReportDef{ID: 0x0A, Len: 385, Dir: ReportDirAccIn},
	ReportDef{ID: 0x0B, Len: 513, Dir: ReportDirAccIn},
	ReportDef{ID: 0x0C, Len: 767, Dir: ReportDirAccIn},

	ReportDef{ID: 0x0D, Len: 5, Dir: ReportDirAccOut},
	ReportDef{ID: 0x0E, Len: 9, Dir: ReportDirAccOut},
	ReportDef{ID: 0x0F, Len: 13, Dir: ReportDirAccOut},
	ReportDef{ID: 0x10, Len: 17, Dir: ReportDirAccOut},
	ReportDef{ID: 0x11, Len: 25, Dir: ReportDirAccOut},
	ReportDef{ID: 0x12, Len: 49, Dir: ReportDirAccOut},
	ReportDef{ID: 0x13, Len: 95, Dir: ReportDirAccOut},
	ReportDef{ID: 0x14, Len: 193, Dir: ReportDirAccOut},
	ReportDef{ID: 0x15, Len: 255, Dir: ReportDirAccOut},
}

// DefaultReportDefs is what the car sees until its speed is known
var DefaultReportDefs = FullSpeedDefs

// OutDefs are the reports of the car at any speed, their IDs do not overlap.
var OutDefs = append(FullSpeedDefs.only(ReportDirAccOut), HighSpeedDefs.only(ReportDirAccOut)...)

func (defs ReportDefs) only(dir ReportDir) (out ReportDefs) {
	for _, d := range defs {
		if d.Dir == dir {
			out = append(out, d)
		}
	}
	return out
}

// Pick finds the best matching report type
func (defs ReportDefs) Pick(payloadSize int, dir ReportDir) (ReportDef, error) {
	var def *ReportDef

	for i := range defs {
		if defs[i].Dir == dir {
			def = &defs[i]
			if defs[i].MaxPayload() >= payloadSize {
				break
			}
		}
	}

	if def == nil {
		return ReportDef{}, errors.New("no matching report found")
	} else {
		return *def, nil
	}
}

// Find finds the report type based on id
func (defs ReportDefs) Find(id int) (ReportDef, error) {
	for i := range defs {
		if defs[i].ID == id {
			return defs[i], nil
		}
	}
	return ReportDef{}, fmt.Errorf("report id no found: %#v", id)
}
