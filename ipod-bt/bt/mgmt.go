package bt

import (
	"encoding/binary"
	"errors"
	"fmt"
	"time"

	"golang.org/x/sys/unix"
)

// The kernel's Bluetooth management interface, for what bluetoothd does not
// expose on D-Bus.
const (
	mgmtSetSSP        = 0x000b
	mgmtSetDevClass   = 0x000e
	mgmtSetSecureConn = 0x002d
	mgmtReadInfo      = 0x0004

	mgmtEvCmdComplete = 0x0001
	mgmtEvCmdStatus   = 0x0002

	mgmtStatusBusy = 0x0a

	mgmtSettingSSP = 1 << 6
)

type mgmt struct{ fd int }

func openMgmt() (*mgmt, error) {
	fd, err := unix.Socket(unix.AF_BLUETOOTH, unix.SOCK_RAW|unix.SOCK_CLOEXEC, unix.BTPROTO_HCI)
	if err != nil {
		return nil, err
	}
	const devNone = 0xffff
	if err := unix.Bind(fd, &unix.SockaddrHCI{Dev: devNone, Channel: unix.HCI_CHANNEL_CONTROL}); err != nil {
		unix.Close(fd)
		return nil, err
	}
	tv := unix.NsecToTimeval((3 * time.Second).Nanoseconds())
	unix.SetsockoptTimeval(fd, unix.SOL_SOCKET, unix.SO_RCVTIMEO, &tv)
	return &mgmt{fd}, nil
}

func (m *mgmt) Close() { unix.Close(m.fd) }

func (m *mgmt) once(op, index uint16, params []byte) (status byte, reply []byte, err error) {
	pkt := binary.LittleEndian.AppendUint16(nil, op)
	pkt = binary.LittleEndian.AppendUint16(pkt, index)
	pkt = binary.LittleEndian.AppendUint16(pkt, uint16(len(params)))
	if _, err := unix.Write(m.fd, append(pkt, params...)); err != nil {
		return 0, nil, err
	}
	buf := make([]byte, 4096)
	for deadline := time.Now().Add(3 * time.Second); time.Now().Before(deadline); {
		n, err := unix.Read(m.fd, buf)
		if errors.Is(err, unix.EINTR) {
			continue
		}
		if err != nil {
			return 0, nil, err
		}
		if n < 9 || binary.LittleEndian.Uint16(buf[2:]) != index || binary.LittleEndian.Uint16(buf[6:]) != op {
			continue // an unrelated event
		}
		switch binary.LittleEndian.Uint16(buf) {
		case mgmtEvCmdComplete, mgmtEvCmdStatus:
			return buf[8], buf[9:n], nil
		}
	}
	return 0, nil, errors.New("timeout")
}

// command retries while bluetoothd is busy setting up the adapter
func (m *mgmt) command(op, index uint16, params []byte) ([]byte, error) {
	for try := 0; ; try++ {
		status, reply, err := m.once(op, index, params)
		switch {
		case err != nil:
			return nil, fmt.Errorf("mgmt command %#04x: %v", op, err)
		case status == 0:
			return reply, nil
		case status != mgmtStatusBusy || try == 20:
			return nil, fmt.Errorf("mgmt command %#04x: status %#02x", op, status)
		}
		time.Sleep(100 * time.Millisecond)
	}
}

// setupController sets the class of device to "car audio" and selects how
// pairing works. A PIN only exists in the pairing scheme that predates Secure
// Simple Pairing, so a fixed PIN means that the latter has to be off.
func setupController(index uint16, pin bool) error {
	m, err := openMgmt()
	if err != nil {
		return err
	}
	defer m.Close()

	// major class audio/video, minor class car audio. Phones try 0000 on
	// their own for this class.
	if _, err := m.command(mgmtSetDevClass, index, []byte{0x04, 0x08 << 2}); err != nil {
		return err
	}
	if pin {
		// Refused by controllers that do not have it
		m.command(mgmtSetSecureConn, index, []byte{0})
		if _, err := m.command(mgmtSetSSP, index, []byte{0}); err != nil {
			return err
		}
	} else {
		if _, err := m.command(mgmtSetSSP, index, []byte{1}); err != nil {
			return err
		}
		m.command(mgmtSetSecureConn, index, []byte{1})
	}

	// address, version, manufacturer, supported settings, current settings
	info, err := m.command(mgmtReadInfo, index, nil)
	if err != nil {
		return err
	}
	if len(info) < 17 {
		return errors.New("short controller info")
	}
	if ssp := binary.LittleEndian.Uint32(info[13:])&mgmtSettingSSP != 0; ssp == pin {
		return errors.New("the controller did not accept the pairing mode")
	}
	return nil
}
