package iapsrv

import (
	"encoding/binary"
	"time"

	ipod "ipodbt/iap"
	dispremote "ipodbt/iap/lingo-dispremote"
	"ipodbt/player"
)

func (s *Server) stateInfo(info dispremote.InfoType) interface{} {
	now := s.now()
	switch info {
	case dispremote.InfoTypeTrackPositionMs:
		return &dispremote.InfoTrackPositionMs{TrackPositionMs: ms(s.position())}
	case dispremote.InfoTypeTrackIndex:
		return &dispremote.InfoTrackIndex{TrackIndex: currentTrack}
	case dispremote.InfoTypeChapterIndex:
		return &dispremote.InfoChapterIndex{TrackIndex: currentTrack, ChapterCount: 0, ChapterIndex: 0xffff}
	case dispremote.InfoTypePlayStatus:
		return &dispremote.InfoPlayStatus{PlayStatus: s.playStatus(s.state)}
	case dispremote.InfoTypeVolume:
		return &dispremote.InfoVolume{UIVolumeLevel: 255}
	case dispremote.InfoTypePower:
		return &dispremote.InfoPower{PowerState: 0x05, BatteryLevel: 255}
	case dispremote.InfoTypeEqualizer:
		return &dispremote.InfoEqualizer{}
	case dispremote.InfoTypeShuffle:
		return &dispremote.InfoShuffle{ShuffleState: ipod.BoolToByte(s.state.Shuffle)}
	case dispremote.InfoTypeRepeat:
		return &dispremote.InfoRepeat{RepeatState: uint8(s.state.Repeat)}
	case dispremote.InfoTypeDateTime:
		return &dispremote.InfoDateTime{
			Year: uint16(now.Year()), Month: uint8(now.Month()), Day: uint8(now.Day()),
			Hour: uint8(now.Hour()), Minute: uint8(now.Minute()),
		}
	case dispremote.InfoTypeAlarm:
		return &dispremote.InfoAlarm{}
	case dispremote.InfoTypeBacklight:
		return &dispremote.InfoBacklight{BacklightLevel: 255}
	case dispremote.InfoTypeHoldSwitch:
		return &dispremote.InfoHoldSwitch{}
	case dispremote.InfoTypeSoundCheck:
		return &dispremote.InfoSoundCheck{}
	case dispremote.InfoTypeAudiobookSpeed:
		return &dispremote.InfoAudiobookSpeed{}
	case dispremote.InfoTypeTrackPositionSec:
		return &dispremote.InfoTrackPositionSec{TrackPositionSec: uint16(ms(s.position()) / 1000)}
	case dispremote.InfoTypeVolume2:
		return &dispremote.InfoVolume2{UIVolumeLevel: 255, AbsoluteVolumeLevel: 255}
	}
	return nil
}

func (s *Server) trackInfo(info dispremote.TrackInfoType) interface{} {
	t := s.track(s.state)
	switch info {
	case dispremote.TrackInfoTypeCaps:
		return &dispremote.TrackInfoCaps{TrackTotalMs: ms(t.Duration)}
	case dispremote.TrackInfoTypeChapterTimeName:
		return &dispremote.TrackInfoChapterTimeName{ChapterName: ipod.StringToBytes("")}
	case dispremote.TrackInfoTypeArtist:
		return &dispremote.TrackInfoArtist{Name: ipod.StringToBytes(t.Artist)}
	case dispremote.TrackInfoTypeAlbum:
		return &dispremote.TrackInfoAlbum{Name: ipod.StringToBytes(t.Album)}
	case dispremote.TrackInfoTypeGenre:
		return &dispremote.TrackInfoGenre{Name: ipod.StringToBytes(t.Genre)}
	case dispremote.TrackInfoTypeTrack:
		return &dispremote.TrackInfoTrack{Title: ipod.StringToBytes(t.Title)}
	case dispremote.TrackInfoTypeComposer:
		return &dispremote.TrackInfoComposer{Name: ipod.StringToBytes("")}
	case dispremote.TrackInfoTypeLyrics:
		return &dispremote.TrackInfoLyrics{Lyrics: ipod.StringToBytes("")}
	case dispremote.TrackInfoTypeArtworkCount:
		return &dispremote.TrackInfoArtworkCount{None: 0x08}
	}
	return nil
}

func (s *Server) handleDispRemote(req *ipod.Command) {
	ack := func(status dispremote.ACKStatus) {
		ipod.Respond(req, s, &dispremote.ACK{Status: status, CmdID: uint8(req.ID.CmdID())})
	}
	ackIf := func(ok bool) {
		if ok {
			ack(dispremote.ACKStatusSuccess)
		} else {
			ack(dispremote.ACKStatusBadParam)
		}
	}

	switch msg := req.Payload.(type) {
	case *dispremote.ACK:

	case *dispremote.GetCurrentEQProfileIndex:
		ipod.Respond(req, s, &dispremote.RetCurrentEQProfileIndex{})
	case *dispremote.SetCurrentEQProfileIndex:
		ackIf(msg.CurrentEQIndex == 0)
	case *dispremote.GetNumEQProfiles:
		ipod.Respond(req, s, &dispremote.RetNumEQProfiles{NumEQProfiles: 1})
	case *dispremote.GetIndexedEQProfileName:
		ipod.Respond(req, s, &dispremote.RetIndexedEQProfileName{EQProfileName: ipod.StringToBytes("Off")})

	case *dispremote.SetRemoteEventNotification:
		s.dispEvents = msg.EventMask
		s.changed = 0
		ack(dispremote.ACKStatusSuccess)
	case *dispremote.GetRemoteEventStatus:
		ipod.Respond(req, s, &dispremote.RetRemoteEventStatus{EventStatus: s.changed})
		s.changed = 0

	case *dispremote.GetiPodStateInfo:
		info := s.stateInfo(msg.InfoType)
		if info == nil {
			ack(dispremote.ACKStatusBadParam)
			return
		}
		ipod.Respond(req, s, &dispremote.RetiPodStateInfo{InfoType: msg.InfoType, InfoData: info})
	case *dispremote.SetiPodStateInfo:
		ack(s.setStateInfo(msg.InfoType, msg.InfoData))

	case *dispremote.GetPlayStatus:
		ipod.Respond(req, s, &dispremote.RetPlayStatus{
			PlayState:   byte(s.playStatus(s.state)),
			TrackIndex:  currentTrack,
			TrackLength: ms(s.track(s.state).Duration),
			TrackPos:    ms(s.position()),
		})
	case *dispremote.SetCurrentPlayingTrack:
		ackIf(msg.TrackIndex < playlistLen)
		if msg.TrackIndex < playlistLen {
			s.selectTrack(msg.TrackIndex)
		}
	case *dispremote.GetIndexedPlayingTrackInfo:
		info := s.trackInfo(msg.InfoType)
		if info == nil {
			ack(dispremote.ACKStatusBadParam)
			return
		}
		ipod.Respond(req, s, &dispremote.RetIndexedPlayingTrackInfo{InfoType: msg.InfoType, InfoData: info})
	case *dispremote.GetNumPlayingTracks:
		ipod.Respond(req, s, &dispremote.RetNumPlayingTracks{NumPlayTracks: playlistLen})

	case *dispremote.GetArtworkFormats:
		ipod.Respond(req, s, &dispremote.RetArtworkFormats{})
	case *dispremote.GetTrackArtworkTimes:
		ipod.Respond(req, s, &dispremote.RetTrackArtworkTimes{})
	case *dispremote.GetPowerBatteryState:
		ipod.Respond(req, s, &dispremote.RetPowerBatteryState{PowerState: 0x05, BatteryLevel: 255})
	case *dispremote.GetSoundCheckState:
		ipod.Respond(req, s, &dispremote.RetSoundCheckState{})
	case *dispremote.SetSoundCheckState:
		ack(dispremote.ACKStatusSuccess)

	default:
		ack(dispremote.ACKStatusBadParam)
	}
}

func (s *Server) setStateInfo(info dispremote.InfoType, data []byte) dispremote.ACKStatus {
	if len(data) == 0 {
		return dispremote.ACKStatusBadParam
	}
	switch info {
	case dispremote.InfoTypeTrackIndex:
		if len(data) < 4 || binary.BigEndian.Uint32(data) >= playlistLen {
			return dispremote.ACKStatusBadParam
		}
		s.selectTrack(binary.BigEndian.Uint32(data))
	case dispremote.InfoTypeTrackPositionMs, dispremote.InfoTypeTrackPositionSec:
		// Bluetooth has no way to jump to a position. SetState and Tick only
		// report changes, so make the next one correct the display of the car.
		s.lastPos, s.lastPosAt = -1, time.Time{}
		return dispremote.ACKStatusFailed
	case dispremote.InfoTypePlayStatus:
		switch dispremote.PlayStatusType(data[0]) {
		case dispremote.PlayStatusStopped, dispremote.PlayStatusPaused:
			s.do(player.Pause)
		case dispremote.PlayStatusPlaying:
			s.do(player.Play)
		case dispremote.PlayStatusFF:
			s.seek(player.FastForward)
		case dispremote.PlayStatusREW:
			s.seek(player.Rewind)
		case dispremote.PlayStatusEndFFREW:
			s.endSeek()
		default:
			return dispremote.ACKStatusBadParam
		}
	case dispremote.InfoTypeShuffle:
		if data[0] == 0 {
			s.do(player.ShuffleOff)
		} else {
			s.do(player.ShuffleOn)
		}
	case dispremote.InfoTypeRepeat:
		return dispremote.ACKStatus(s.setRepeat(data[0]))
	case dispremote.InfoTypeVolume, dispremote.InfoTypeVolume2, dispremote.InfoTypeEqualizer:
		// the volume is up to the car
	default:
		return dispremote.ACKStatusFailed
	}
	return dispremote.ACKStatusSuccess
}

func (s *Server) setRepeat(mode byte) byte {
	if mode > 2 {
		return byte(dispremote.ACKStatusBadParam)
	}
	s.do([...]player.Action{player.SetRepeatOff, player.SetRepeatOne, player.SetRepeatAll}[mode])
	return 0
}
