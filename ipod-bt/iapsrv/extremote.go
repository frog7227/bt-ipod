package iapsrv

import (
	ipod "ipodbt/iap"
	extremote "ipodbt/iap/lingo-extremote"
	"ipodbt/player"
)

const extMajor, extMinor = 1, 13

// maxRecords bounds a single database listing.
const maxRecords = playlistLen

func (s *Server) extTrackInfo(info extremote.TrackInfoType) interface{} {
	t := s.track(s.state)
	switch info {
	case extremote.TrackInfoCaps:
		return &extremote.TrackCaps{TrackLength: ms(t.Duration)}
	case extremote.TrackInfoGenre:
		return &extremote.TrackText{Text: ipod.StringToBytes(t.Genre)}
	case extremote.TrackInfoPodcastName, extremote.TrackInfoComposer:
		return &extremote.TrackText{Text: ipod.StringToBytes("")}
	case extremote.TrackInfoReleaseDate:
		return &extremote.TrackReleaseDate{}
	case extremote.TrackInfoDescription, extremote.TrackInfoLyrics:
		return &extremote.TrackLongText{Text: ipod.StringToBytes("")}
	case extremote.TrackInfoArtworkCount:
		return struct{}{}
	}
	return nil
}

// The database consists of the made up playlist, once as "all songs" and once
// as the only regular playlist. Its order is a different one: a 2020 Bolt always
// marks the first row as the one that plays. It also reads the names only once,
// usually before there is a phone, so they are the same for every song.
func (s *Server) recordCount(cat extremote.DBCategoryType) int {
	switch cat {
	case extremote.DbCategoryPlaylist:
		return 2 // 0 is the iPod itself
	case extremote.DbCategoryArtist, extremote.DbCategoryAlbum, extremote.DbCategoryGenre:
		return 1
	case extremote.DbCategoryTrack:
		return playlistLen
	}
	return 0
}

func (s *Server) recordName(cat extremote.DBCategoryType, index uint32) string {
	t := s.track(s.state)
	or := func(name, fallback string) string {
		if name == "" {
			return fallback
		}
		return name
	}
	switch cat {
	case extremote.DbCategoryPlaylist:
		if index == 0 {
			return s.opts.Name
		}
		return "Bluetooth"
	case extremote.DbCategoryArtist:
		return or(t.Artist, "Unknown Artist")
	case extremote.DbCategoryAlbum:
		return or(t.Album, "Unknown Album")
	case extremote.DbCategoryGenre:
		return or(t.Genre, "Unknown Genre")
	}
	return [playlistLen]string{"Current song", "Next song", "Previous song"}[index%playlistLen]
}

func (s *Server) handleExtRemote(req *ipod.Command) {
	ack := func(status extremote.ACKStatus) {
		ipod.Respond(req, s, &extremote.ACK{Status: status, CmdID: req.ID.CmdID()})
	}
	ok := func() { ack(extremote.ACKStatusSuccess) }

	switch msg := req.Payload.(type) {
	case *extremote.ACK:

	case *extremote.RequestProtocolVersion:
		ipod.Respond(req, s, &extremote.ReturnProtocolVersion{Major: extMajor, Minor: extMinor})
	case *extremote.RequestiPodName:
		ipod.Respond(req, s, &extremote.ReturniPodName{Name: ipod.StringToBytes(s.opts.Name)})

	// chapters, audiobooks
	case *extremote.GetCurrentPlayingTrackChapterInfo:
		ipod.Respond(req, s, &extremote.ReturnCurrentPlayingTrackChapterInfo{CurrentChapterIndex: -1})
	case *extremote.GetCurrentPlayingTrackChapterPlayStatus:
		ipod.Respond(req, s, &extremote.ReturnCurrentPlayingTrackChapterPlayStatus{})
	case *extremote.GetCurrentPlayingTrackChapterName:
		ipod.Respond(req, s, &extremote.ReturnCurrentPlayingTrackChapterName{ChapterName: ipod.StringToBytes("")})
	case *extremote.SetCurrentPlayingTrackChapter:
		ack(extremote.ACKStatusFailed)
	case *extremote.GetAudiobookSpeed:
		ipod.Respond(req, s, &extremote.ReturnAudiobookSpeed{})
	case *extremote.SetAudiobookSpeed:
		ok()

	// now playing
	case *extremote.GetPlayStatus:
		ipod.Respond(req, s, &extremote.ReturnPlayStatus{
			TrackLength:   ms(s.track(s.state).Duration),
			TrackPosition: ms(s.position()),
			State:         extremote.PlayerState(s.playStatus(s.state)),
		})
	case *extremote.GetCurrentPlayingTrackIndex:
		ipod.Respond(req, s, &extremote.ReturnCurrentPlayingTrackIndex{TrackIndex: currentTrack})
	case *extremote.GetNumPlayingTracks:
		ipod.Respond(req, s, &extremote.ReturnNumPlayingTracks{NumTracks: playlistLen})
	// Only the current track is known. The index is ignored, the car may
	// still ask for the one it was last told about.
	case *extremote.GetIndexedPlayingTrackTitle:
		ipod.Respond(req, s, &extremote.ReturnIndexedPlayingTrackTitle{Title: ipod.StringToBytes(s.track(s.state).Title)})
	case *extremote.GetIndexedPlayingTrackArtistName:
		ipod.Respond(req, s, &extremote.ReturnIndexedPlayingTrackArtistName{ArtistName: ipod.StringToBytes(s.track(s.state).Artist)})
	case *extremote.GetIndexedPlayingTrackAlbumName:
		ipod.Respond(req, s, &extremote.ReturnIndexedPlayingTrackAlbumName{AlbumName: ipod.StringToBytes(s.track(s.state).Album)})
	case *extremote.GetIndexedPlayingTrackInfo:
		info := s.extTrackInfo(msg.InfoType)
		if info == nil {
			ack(extremote.ACKStatusBadParam)
			return
		}
		ipod.Respond(req, s, &extremote.ReturnIndexedPlayingTrackInfo{InfoType: msg.InfoType, Info: info})

	case *extremote.GetPBTrackInfo:
		if !s.playingTrackInfo(req, msg) {
			ack(extremote.ACKStatusBadParam)
		}

	case *extremote.SetPlayStatusChangeNotification:
		s.extEvents = msg.EventMask
		ok()
	case *extremote.SetPlayStatusChangeNotificationShort:
		s.extEvents = 0
		if msg.Enabled {
			s.extEvents = extremote.EventsShort
		}
		ok()

	// controls
	case *extremote.PlayControl:
		ack(s.playControl(msg.Cmd))
	case *extremote.SetCurrentPlayingTrack:
		if uint32(msg.TrackIndex) >= playlistLen {
			ack(extremote.ACKStatusBadParam)
			return
		}
		ok()
		s.selectTrack(uint32(msg.TrackIndex))
	case *extremote.PlayCurrentSelection:
		ok()
		// After browsing the index is relative to the selection. Without,
		// it is another way to skip.
		if index := uint32(msg.SelectedTrackIndex); !s.dbTracks && index < playlistLen {
			s.selectTrack(index)
		} else if !s.playing() {
			s.do(player.Play)
		}
		s.dbTracks = false
	case *extremote.GetShuffle:
		ipod.Respond(req, s, &extremote.ReturnShuffle{Mode: extremote.ShuffleMode(ipod.BoolToByte(s.state.Shuffle))})
	case *extremote.SetShuffle:
		ok()
		if msg.Mode == extremote.ShuffleOff {
			s.do(player.ShuffleOff)
		} else {
			s.do(player.ShuffleOn)
		}
	case *extremote.GetRepeat:
		ipod.Respond(req, s, &extremote.ReturnRepeat{Mode: extremote.RepeatMode(s.repeat.told(s.state.Repeat))})
	case *extremote.SetRepeat:
		ack(extremote.ACKStatus(s.setRepeat(byte(msg.Mode))))

	// database
	case *extremote.ResetDBSelection:
		s.dbTracks = true
		ok()
	case *extremote.ResetDBSelectionHierarchy:
		s.dbTracks = true
		if msg.Selection == 0x01 { // audio
			ok()
		} else {
			ack(extremote.ACKStatusFailed)
		}
	case *extremote.SelectDBRecord:
		s.selectRecord(msg.CategoryType, msg.RecordIndex, ok)
	case *extremote.SelectSortDBRecord:
		s.selectRecord(msg.CategoryType, msg.RecordIndex, ok)
	case *extremote.GetNumberCategorizedDBRecords:
		ipod.Respond(req, s, &extremote.ReturnNumberCategorizedDBRecords{RecordCount: int32(s.recordCount(msg.CategoryType))})
	case *extremote.RetrieveCategorizedDatabaseRecords:
		first, end := int64(msg.Offset), int64(s.recordCount(msg.CategoryType))
		if msg.Count >= 0 && first+int64(msg.Count) < end { // -1 is all
			end = first + int64(msg.Count)
		}
		if first >= end {
			ack(extremote.ACKStatusBadParam)
			return
		}
		for i := first; i < end; i++ {
			ipod.Respond(req, s, &extremote.ReturnCategorizedDatabaseRecord{
				RecordCategoryIndex: uint32(i),
				String:              ipod.StringToBytes(s.recordName(msg.CategoryType, uint32(i))),
			})
		}

	// artwork, display
	case *extremote.GetArtworkFormats:
		ipod.Respond(req, s, &extremote.RetArtworkFormats{})
	case *extremote.GetTrackArtworkTimes:
		ipod.Respond(req, s, &extremote.RetTrackArtworkTimes{})
	case *extremote.GetTrackArtworkData:
		ack(extremote.ACKStatusFailed)
	case *extremote.SetDisplayImage:
		ok()
	case *extremote.GetMonoDisplayImageLimits:
		ipod.Respond(req, s, &extremote.ReturnMonoDisplayImageLimits{MaxWidth: 640, MaxHeight: 960, PixelFormat: 0x01})
	case *extremote.GetColorDisplayImageLimits:
		ipod.Respond(req, s, &extremote.ReturnColorDisplayImageLimits{MaxWidth: 640, MaxHeight: 960, PixelFormat: 0x02})

	default:
		if _, unknown := req.Payload.(ipod.UnknownPayload); unknown && req.ID.CmdID() == 0x0032 {
			ok() // SetDisplayImage carries image data
			return
		}
		ack(extremote.ACKStatusBadParam)
	}
}

func (s *Server) selectRecord(cat extremote.DBCategoryType, index int32, ok func()) {
	s.dbTracks = true
	ok()
	// Selecting a track starts it.
	if cat == extremote.DbCategoryTrack && index >= 0 && index < playlistLen {
		s.selectTrack((uint32(index) + currentTrack) % playlistLen)
	}
}

func (s *Server) playControl(cmd extremote.PlayControlCmd) extremote.ACKStatus {
	switch cmd {
	case extremote.PlayControlToggle:
		s.playPause()
	case extremote.PlayControlStop, extremote.PlayControlPause:
		s.do(player.Pause)
	case extremote.PlayControlPlay:
		s.do(player.Play)
	case extremote.PlayControlNextTrack, extremote.PlayControlNext, extremote.PlayControlNextChapter:
		s.do(player.Next)
	case extremote.PlayControlPrevTrack, extremote.PlayControlPrev, extremote.PlayControlPrevChapter:
		s.do(player.Previous)
	case extremote.PlayControlStartFF:
		s.seek(player.FastForward)
	case extremote.PlayControlStartRew:
		s.seek(player.Rewind)
	case extremote.PlayControlEndFFRew:
		s.endSeek()
	default:
		return extremote.ACKStatusBadParam
	}
	return extremote.ACKStatusSuccess
}
