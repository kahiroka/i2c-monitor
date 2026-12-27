RP2040-Based I²C Monitor and Target Emulator
Software and Hardware Requirements Specification
Document Version: 1.0 Target Platform: Raspberry Pi RP2040 Document Status: Draft
 
⸻
 
1. Introduction
1.1 Purpose
This document specifies the functional and non-functional requirements for an I²C Monitor and Target Emulator based on the Raspberry Pi RP2040 microcontroller.
The device provides two primary operating capabilities:
1. I²C Monitor: Passively observes I²C bus transactions and captures communication data without interfering with bus operation.
2. I²C Target Emulator: Emulates an I²C target device, allowing an external I²C controller to communicate with the RP2040 as if it were a real peripheral.
The device is intended for embedded system development, hardware debugging, reverse engineering, protocol analysis, and peripheral device emulation.
1.2 Scope
The system shall support:
* Passive I²C bus monitoring.
* I²C target device emulation.
* Runtime configuration of the emulated target address.
* Capture and timestamping of I²C transactions.
* USB-based communication with a host computer.
* Configurable response data and register maps.
* Detection of I²C protocol errors and abnormal bus conditions.
1.3 System Architecture
The system consists of the following components:
* RP2040 microcontroller.
* PIO-based I²C protocol engine.
* GPIO interface for SDA and SCL.
* USB device interface.
* Host-side control and monitoring software.
* Transaction buffer in SRAM.
The PIO subsystem is responsible for deterministic signal-level operations, while the ARM Cortex-M0+ cores handle transaction processing, configuration, buffering, and USB communication.
2. Hardware Requirements
2.1 Microcontroller
Item	Requirement
MCU	Raspberry Pi RP2040
CPU	Dual-core ARM Cortex-M0+
Clock	Up to 133 MHz (configurable)
SRAM	264 KB
Programmable I/O	8 state machines
USB	USB 1.1 Device
GPIO Logic	3.3 V
Firmware	C/C++ SDK
2.2 I²C Interface
The device shall provide one I²C interface consisting of:
* SDA: Serial Data
* SCL: Serial Clock
Both signals shall support open-drain operation.
The hardware interface shall use external pull-up resistors or configurable external pull-up connections.
Electrical requirements:
* Logic voltage: 3.3 V nominal.
* Open-drain signaling.
* No active push-pull drive on SDA or SCL.
* High-impedance behavior when the device is not driving the bus.
* Protection against accidental connection to incompatible voltage levels is recommended.
The design shall not assume that 5 V tolerant GPIO operation is available.
2.3 Connection Modes
The hardware shall support the following connection configurations:
Mode	SDA	SCL	Description
Monitor	Input	Input	Passive bus observation
Target	Open-drain	Open-drain	Target device emulation
Disabled	High impedance	High impedance	Bus disconnection
The monitor mode must not electrically interfere with the I²C bus.
The target mode shall only pull the bus lines LOW or release them to HIGH impedance.
3. I²C Protocol Requirements
3.1 Supported Protocol
The implementation shall support the following I²C modes:
Mode	Maximum Clock Frequency
Standard Mode	100 kHz
Fast Mode	400 kHz
Fast Mode Plus	1 MHz (target-dependent)
Fast Mode Plus support is subject to hardware timing validation.
3.2 Addressing
The following addressing features shall be supported:
* 7-bit addressing.
* Address matching.
* Read and write transaction identification.
* General Call detection.
* Repeated START detection.
10-bit addressing may be implemented as an optional extension.
3.3 Protocol Events
The monitor shall recognize:
* START condition.
* Repeated START condition.
* STOP condition.
* Address phase.
* Read/Write direction bit.
* ACK.
* NACK.
* Data bytes.
* Clock stretching.
* Bus error conditions.
The monitor shall preserve transaction ordering and associate data bytes with their corresponding address and direction.
4. I²C Monitor Requirements
4.1 Passive Monitoring
The monitor shall capture I²C communication without transmitting data or generating clock signals.
The monitor must not pull SDA or SCL LOW during normal monitoring operation.
4.2 Transaction Capture
Each captured transaction shall include:
* Timestamp.
* Target address.
* Transaction direction (READ/WRITE).
* Data bytes.
* ACK/NACK status.
* START and STOP information.
* Error flags.
4.3 Timestamping
The system shall timestamp captured events using an RP2040 hardware timer or equivalent timing mechanism.
Timestamp resolution should be configurable, with a target resolution of 1 microsecond or better.
4.4 Trigger Functions
The monitor should provide configurable triggers:
* Address match.
* Read/Write direction.
* Data byte match.
* START condition.
* STOP condition.
* NACK detection.
* Bus error detection.
4.5 Buffering
Captured transactions shall be stored in a circular buffer in SRAM.
The firmware shall support:
* Continuous capture.
* Buffer overflow detection.
* Capture pause.
* Capture resume.
* Host-controlled buffer retrieval.
The firmware shall report dropped transactions or bytes when buffer capacity is exceeded.
5. I²C Target Emulator Requirements
5.1 Target Device Emulation
The device shall emulate an I²C target peripheral.
An external I²C controller shall be able to communicate with the RP2040 using the configured target address.
The emulator shall support:
* Address recognition.
* ACK/NACK generation.
* Data reception.
* Data transmission.
* Repeated START handling.
* STOP detection.
* Clock stretching, when enabled.
5.2 Target Address Configuration
The target address shall be configurable at runtime.
Requirements:
* Configurable 7-bit address.
* Address changes without firmware recompilation.
* Configurable address enable/disable.
* Optional General Call support.
5.3 Register-Based Emulation
The emulator shall provide a configurable register map.
The register map shall support:
* Register address.
* Register value.
* Read-only registers.
* Read/write registers.
* Write-only registers.
* Configurable register size.
* Sequential register access.
A typical transaction shall follow this sequence:
1. Controller sends START.
2. Controller sends target address with WRITE.
3. Target acknowledges the address.
4. Controller sends register address.
5. Target acknowledges the register address.
6. Controller sends STOP or generates a repeated START.
7. Controller sends target address with READ.
8. Target transmits the selected register value.
9. Controller acknowledges or terminates the read.
10. Controller sends STOP.
5.4 Response Configuration
The host software shall be able to configure:
* Register contents.
* Default response values.
* Response to specific commands.
* NACK behavior.
* Read response sequences.
* Register auto-increment behavior.
5.5 Clock Stretching
The target emulator should support clock stretching.
Clock stretching shall be implemented by holding SCL LOW using open-drain control.
The firmware shall provide:
* Enable/disable configuration.
* Configurable stretching timeout.
* Timeout error reporting.
Clock stretching must not be enabled unless the external controller supports it.
5.6 Dynamic Response
The emulator should allow firmware callbacks to generate responses dynamically.
For example:
* Return different values depending on the register address.
* Update internal register values after a write.
* Generate status values based on internal state.
* Simulate peripheral errors or unexpected responses.
6. Operating Modes
The device shall support the following operating modes.
Mode	Description
Monitor Only	Passive observation of the I²C bus
Target Only	Emulates an I²C target
Monitor + Target	Simultaneous monitoring and target emulation
Disabled	SDA/SCL are released to high impedance
In Monitor + Target mode, the monitor shall capture both external bus activity and the emulator’s own transactions.
The implementation shall distinguish between externally observed bus events and events generated by the emulator where possible.
7. USB Host Interface
7.1 USB Communication
The RP2040 shall communicate with a host computer through USB.
USB CDC (Virtual COM Port) shall be supported as the minimum communication interface.
The USB interface shall provide:
* Device configuration.
* Monitor data streaming.
* Target emulator configuration.
* Register map updates.
* Firmware diagnostics.
* Device status reporting.
7.2 Command Protocol
The host interface shall use a structured command protocol.
The protocol should support JSON or a compact binary format.
Suggested commands:
Command	Function
GET_INFO	Retrieve device information
GET_STATUS	Retrieve operating status
SET_MODE	Configure operating mode
SET_ADDRESS	Configure target address
START_CAPTURE	Start monitoring
STOP_CAPTURE	Stop monitoring
GET_CAPTURE	Retrieve captured transactions
SET_REGISTER	Configure register contents
GET_REGISTER	Read register contents
SET_TRIGGER	Configure capture triggers
RESET	Reset the device
All commands shall return a success or error status.
8. Firmware Architecture
8.1 Software Components
The firmware shall consist of the following modules:
1. USB Communication Manager
2. Command Parser
3. I²C Monitor Engine
4. I²C Target Engine
5. PIO Driver
6. Transaction Buffer Manager
7. Register Map Manager
8. Timestamp Manager
9. Error Handling Module
8.2 PIO Implementation
PIO shall be used for timing-sensitive I²C signal processing.
The implementation should separate:
* SDA/SCL sampling.
* START/STOP detection.
* Bit-level data reception.
* ACK/NACK detection.
* Target address matching.
* Target data transmission.
* Clock stretching control.
PIO state machine allocation shall be optimized to minimize CPU intervention.
The firmware shall avoid unnecessary CPU polling for individual I²C bits.
8.3 Dual-Core Architecture
The two RP2040 CPU cores may be assigned as follows:
Core 0:
* I²C protocol management.
* Transaction processing.
* Register map management.
* PIO state machine coordination.
Core 1:
* USB communication.
* Command processing.
* Data streaming.
* Configuration management.
Inter-core communication shall use thread-safe queues or equivalent synchronization mechanisms.
PIO interrupt handling and shared SRAM access shall be designed to avoid data corruption and excessive latency.
9. Performance Requirements
The following values are initial design targets and shall be verified during implementation.
Parameter	Target
Standard Mode	100 kHz
Fast Mode	400 kHz
Fast Mode Plus	1 MHz, subject to validation
Timestamp Resolution	1 µs or better
Address Support	7-bit
Monitor Data Loss	Zero under defined test conditions
Target Response	Within the applicable I²C timing requirements
USB Interface	USB CDC
Configuration	Runtime configurable
The system shall prioritize reliable protocol capture and deterministic target responses over host-side display performance.
10. Error Handling and Diagnostics
The system shall detect and report:
* Invalid START/STOP sequences.
* Unexpected bus state transitions.
* Address NACK.
* Data NACK.
* Buffer overflow.
* PIO FIFO overflow or underflow.
* Clock stretching timeout.
* USB communication errors.
* Target response timeout.
* Bus stuck LOW conditions.
Error information shall be available through the USB interface.
11. Host Software
A host-side application is recommended.
The application should provide:
* Live I²C transaction display.
* Address filtering.
* Data filtering.
* Transaction decoding.
* Timestamp display.
* Register map configuration.
* Target emulator configuration.
* Capture export to CSV or JSON.
* Binary capture file export.
The application should support Windows and Linux.
12. Testing Requirements
12.1 Monitor Tests
* Verify START and STOP detection.
* Verify address decoding.
* Verify ACK/NACK detection.
* Verify repeated START handling.
* Verify continuous capture.
* Verify buffer overflow reporting.
* Verify passive electrical behavior.
12.2 Target Emulator Tests
* Verify address recognition.
* Verify ACK/NACK generation.
* Verify register writes.
* Verify register reads.
* Verify sequential reads.
* Verify repeated START handling.
* Verify clock stretching.
* Verify operation at 100 kHz and 400 kHz.
12.3 Stress Tests
* Continuous bus traffic.
* Maximum supported clock frequency.
* Back-to-back transactions.
* Long read/write sequences.
* USB streaming under heavy traffic.
* Simultaneous monitoring and target emulation.
* Host disconnection and reconnection.
13. Safety and Electrical Constraints
* SDA and SCL shall never be driven HIGH actively.
* Open-drain signaling shall be used for target operation.
* The monitor shall remain electrically passive.
* GPIO voltage shall remain within RP2040 electrical limits.
* External level shifters shall be used when interfacing with incompatible voltage domains.
* Pull-up resistance shall be selected according to bus capacitance and supported clock frequency.
* The hardware shall provide a means to disconnect the emulator from the bus.
14. Future Extensions
The architecture should allow future extensions, including:
* 10-bit addressing.
* Multiple target addresses.
* SMBus protocol support.
* I²C fault injection.
* Programmable ACK/NACK sequences.
* Configurable response delays.
* Protocol replay.
* Logic analyzer integration.
* Triggered pre/post-capture.
* Multiple I²C channels using additional GPIO and PIO resources.
15. Acceptance Criteria
The product shall be considered acceptable when:
1. It can passively monitor an operational I²C bus without interfering with communication.
2. It can decode standard 7-bit I²C transactions.
3. It can emulate a configurable I²C target device.
4. It can respond correctly to read and write operations.
5. It can support repeated START conditions.
6. It can stream captured transactions to a host computer through USB.
7. It can operate in Monitor Only, Target Only, and Monitor + Target modes.
8. It can detect and report protocol errors and buffer overflow conditions.
9. It passes the defined functional and stress tests.

