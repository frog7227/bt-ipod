package iapsrv

import ipod "ipodbt/iap"

// Model is what differs between iPods in the eyes of the car.
type Model struct {
	Software [3]uint8
	ID       uint32
	Number   string
	Options  uint64
	Lingoes  map[uint8][2]uint8 // versions
	IDPS     bool               // knows the newer way to identify a car
}

// Classic is a copy of a genuine one, see tests/iap-ask.py. It has no IDPS,
// cars fall back to IdentifyDeviceLingoes then.
var Classic = Model{
	Software: [3]uint8{1, 1, 2},
	ID:       0x00130000,
	Number:   "MB147LL",
	Options:  1,
	Lingoes: map[uint8][2]uint8{
		ipod.LingoGeneralID:       {1, 7},
		ipod.LingoSimpleRemoteID:  {1, 2},
		ipod.LingoDisplayRemoteID: {1, 5},
		ipod.LingoExtRemoteID:     {extMajor, extMinor},
		ipod.LingoDigitalAudioID:  {1, 3},
	},
}

var IPhone4 = Model{
	Software: [3]uint8{7, 1, 2},
	ID:       0x00111349,
	Number:   "MC676",
	Lingoes: map[uint8][2]uint8{
		ipod.LingoGeneralID:       {1, 9},
		ipod.LingoSimpleRemoteID:  {1, 4},
		ipod.LingoDisplayRemoteID: {1, 5},
		ipod.LingoExtRemoteID:     {extMajor, extMinor},
		ipod.LingoDigitalAudioID:  {1, 3},
	},
	IDPS: true,
}

// SetModel changes the kind of iPod. To be called while no car is connected.
func (s *Server) SetModel(m Model) {
	s.model = m
	s.Reset()
}

// rejects tells whether this model does not know a packet at all: everything
// that came with IDPS, and the greeting of iAP2.
func (m Model) rejects(pkt []byte) bool {
	if len(pkt) < 2 || pkt[0] != ipod.LingoGeneralID {
		return false
	}
	return pkt[1] == 0xee || !m.IDPS && (pkt[1] == 0x11 || pkt[1] >= 0x2d)
}
