package iapsrv

import (
	"hash/fnv"
	"io"

	ipod "ipodbt/iap"
	extremote "ipodbt/iap/lingo-extremote"
	"ipodbt/player"
)

// GetPBTrackInfo and its reply are how cars from about 2010 on ask for the
// details of a song. Request: first index (4), number of tracks (4), one bit
// for each kind of information, bit 0 of the first byte being kind 0. Every
// kind of every track is answered with a packet of its own:
// index (4), kind (1), data.

const (
	kindCaps         = 0
	kindTitle        = 1
	kindArtist       = 2
	kindAlbum        = 3
	kindGenre        = 4
	kindComposer     = 5
	kindDuration     = 6 // ms
	kindUID          = 7
	kindChapterCount = 8
	kindChapterTimes = 9
	kindChapterNames = 10
	kindDescription  = 12
	kindYear         = 19
)

// trackUID tells songs apart. Cars may keep what they know about one.
func trackUID(t player.Track) []byte {
	h := fnv.New64a()
	io.WriteString(h, t.Title+"\x00"+t.Artist+"\x00"+t.Album)
	return h.Sum(nil)
}

// pbTrackInfo returns nil for what does not exist.
func (s *Server) pbTrackInfo(kind int) []byte {
	t := s.track(s.state)
	switch kind {
	case kindCaps:
		return be32(0) // no chapters, artwork, lyrics or video
	case kindTitle:
		return ipod.StringToBytes(t.Title)
	case kindArtist:
		return ipod.StringToBytes(t.Artist)
	case kindAlbum:
		return ipod.StringToBytes(t.Album)
	case kindGenre:
		return ipod.StringToBytes(t.Genre)
	case kindComposer:
		return ipod.StringToBytes("")
	case kindDuration:
		return be32(ms(t.Duration))
	case kindUID:
		return trackUID(t)
	// Without chapters there is still one of each. Their format is not
	// documented anywhere, a 2020 Bolt accepts this one.
	case kindChapterTimes:
		return []byte{0, 0, 0, 0, 0, 0} // number (2), start (4)
	case kindChapterNames:
		return []byte{0, 0, 0} // number (2), name
	case kindDescription:
		// more to come (1), number of the part (2), text. The car may count
		// the replies, so there is one even without a description.
		return []byte{0, 0, 0, 0}
	case kindChapterCount, kindYear:
		return []byte{0, 0}
	}
	return nil
}

// playingTrackInfo answers GetPBTrackInfo. It returns false if the request
// makes no sense.
//
// Whatever track the car asks for, it gets the current song: a 2020 Bolt asks
// for the first one of the list after each change.
//
// If a kind is missing it shows no title at all and repeats the request after 5 s.
func (s *Server) playingTrackInfo(cmd *ipod.Command, req *extremote.GetPBTrackInfo) bool {
	first, count, mask := req.First, req.Count, req.Mask
	if first >= playlistLen {
		return false
	}
	end := uint64(first) + uint64(count) // 0xffffffff: all
	if end > playlistLen {
		end = playlistLen
	}
	sent := false
	for index := first; uint64(index) < end; index++ {
		for kind := 0; kind < len(mask)*8; kind++ {
			if mask[kind/8]&(1<<(kind%8)) == 0 {
				continue
			}
			if info := s.pbTrackInfo(kind); info != nil {
				ipod.Respond(cmd, s, &extremote.RetPBTrackInfo{Index: index, Kind: byte(kind), Info: info})
				sent = true
			}
		}
	}
	return sent
}
