package iapsrv

import (
	"fmt"
	"log"
	"strings"

	ipod "ipodbt/iap"
	general "ipodbt/iap/lingo-general"
)

// device answers the general lingo.
type device struct {
	opts   Options
	model  Model
	uimode general.UIMode
	tokens []general.FIDTokenValue
	events uint64
}

var _ general.DeviceGeneral = (*device)(nil)

func (d *device) UIMode() general.UIMode        { return d.uimode }
func (d *device) SetUIMode(mode general.UIMode) { d.uimode = mode }
func (d *device) Name() string                  { return d.opts.Name }
func (d *device) SerialNum() string             { return d.opts.Serial }

func (d *device) SoftwareVersion() (major, minor, rev uint8) {
	return d.model.Software[0], d.model.Software[1], d.model.Software[2]
}

func (d *device) ModelNum() (id uint32, number string) { return d.model.ID, d.model.Number }
func (d *device) Options() uint64                      { return d.model.Options }

func (d *device) LingoProtocolVersion(lingo uint8) (major, minor uint8, ok bool) {
	v, ok := d.model.Lingoes[lingo]
	return v[0], v[1], ok
}

func (d *device) LingoOptions(lingo uint8) uint64 {
	switch lingo {
	case ipod.LingoGeneralID:
		return 0x000000063DEF73FF
	case ipod.LingoSimpleRemoteID:
		return 0x03 // context specific and audio media controls
	default:
		return 0
	}
}

func (d *device) PrefSettingID(classID uint8) uint8                             { return 0 }
func (d *device) SetPrefSettingID(classID uint8, settingID uint8, restore bool) {}
func (d *device) SetEventNotificationMask(mask uint64)                          { d.events = mask }
func (d *device) EventNotificationMask() uint64                                 { return d.events }
func (d *device) SupportedEventNotificationMask() uint64                        { return 0 }
func (d *device) CancelCommand(lingo uint8, cmd uint16, transaction uint16)     {}
func (d *device) MaxPayload() uint16                                            { return 65535 }
func (d *device) StartIDPS()                                                    { d.tokens = nil }
func (d *device) AccAuthCert(cert []byte)                                       {}

func (d *device) SetToken(token general.FIDTokenValue) error {
	d.tokens = append(d.tokens, token)
	return nil
}

func (d *device) EndIDPS(status general.AccEndIDPSStatus) {
	var info []string
	for _, token := range d.tokens {
		if t, ok := token.Token.(*general.FIDAccInfoToken); ok {
			switch v := t.Value.(type) {
			case []byte:
				key := general.AccInfoType(t.AccInfoType)
				switch key {
				case general.AccInfoName, general.AccInfoMfr, general.AccInfoModel:
					info = append(info, fmt.Sprintf("%v=%q", key, strings.TrimRight(string(v), "\x00")))
				default:
					info = append(info, fmt.Sprintf("%v=%x", key, v))
				}
			}
		}
	}
	log.Printf("car identified: %s", strings.Join(info, " "))
}
