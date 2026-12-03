// Renders a MIDI file to AAC audio with macOS's General MIDI synthesizer (Apple's DLS synth and its
// Roland GS sound set, close to Windows' own). iOS has no General MIDI synthesizer, so games that
// play MIDI music get it rendered once at import, and the runtime plays the renders.
// Usage: midi_render <in.mid> <out.m4a>
import AudioToolbox
import Foundation

func check(_ status: OSStatus, _ what: String) {
    if status != noErr {
        FileHandle.standardError.write("midi_render: \(what) failed (\(status))\n".data(using: .utf8)!)
        exit(1)
    }
}

let args = CommandLine.arguments
guard args.count == 3 else {
    FileHandle.standardError.write("usage: midi_render <in.mid> <out.m4a>\n".data(using: .utf8)!)
    exit(2)
}
let rate = 44100.0

var sequence: MusicSequence?
check(NewMusicSequence(&sequence), "NewMusicSequence")
check(MusicSequenceFileLoad(sequence!, URL(fileURLWithPath: args[1]) as CFURL, .midiType, []), "loading \(args[1])")

// The synth feeds an output unit that is pulled by hand, as fast as it renders.
var graph: AUGraph?
check(NewAUGraph(&graph), "NewAUGraph")
var synthDesc = AudioComponentDescription(componentType: kAudioUnitType_MusicDevice, componentSubType: kAudioUnitSubType_DLSSynth,
                                          componentManufacturer: kAudioUnitManufacturer_Apple, componentFlags: 0, componentFlagsMask: 0)
var outDesc = AudioComponentDescription(componentType: kAudioUnitType_Output, componentSubType: kAudioUnitSubType_GenericOutput,
                                        componentManufacturer: kAudioUnitManufacturer_Apple, componentFlags: 0, componentFlagsMask: 0)
var synthNode = AUNode(), outNode = AUNode()
check(AUGraphAddNode(graph!, &synthDesc, &synthNode), "adding the synth")
check(AUGraphAddNode(graph!, &outDesc, &outNode), "adding the output")
check(AUGraphOpen(graph!), "AUGraphOpen")
check(AUGraphConnectNodeInput(graph!, synthNode, 0, outNode, 0), "connecting the synth")
var output: AudioUnit?
check(AUGraphNodeInfo(graph!, outNode, nil, &output), "AUGraphNodeInfo")
var format = AudioStreamBasicDescription(mSampleRate: rate, mFormatID: kAudioFormatLinearPCM,
                                         mFormatFlags: kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked,
                                         mBytesPerPacket: 8, mFramesPerPacket: 1, mBytesPerFrame: 8,
                                         mChannelsPerFrame: 2, mBitsPerChannel: 32, mReserved: 0)
check(AudioUnitSetProperty(output!, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output, 0, &format,
                           UInt32(MemoryLayout<AudioStreamBasicDescription>.size)), "setting the output format")
check(AUGraphInitialize(graph!), "AUGraphInitialize")
check(MusicSequenceSetAUGraph(sequence!, graph!), "MusicSequenceSetAUGraph")

// The longest track sets the length; a couple of seconds more lets the last notes ring out.
var trackCount: UInt32 = 0
check(MusicSequenceGetTrackCount(sequence!, &trackCount), "MusicSequenceGetTrackCount")
var beats: MusicTimeStamp = 0
for i in 0..<trackCount {
    var track: MusicTrack?
    MusicSequenceGetIndTrack(sequence!, i, &track)
    var length: MusicTimeStamp = 0
    var size = UInt32(MemoryLayout<MusicTimeStamp>.size)
    MusicTrackGetProperty(track!, kSequenceTrackProperty_TrackLength, &length, &size)
    beats = max(beats, length)
}
var seconds: Float64 = 0
check(MusicSequenceGetSecondsForBeats(sequence!, beats, &seconds), "MusicSequenceGetSecondsForBeats")
let totalFrames = Int64((seconds + 2) * rate)

var player: MusicPlayer?
check(NewMusicPlayer(&player), "NewMusicPlayer")
check(MusicPlayerSetSequence(player!, sequence), "MusicPlayerSetSequence")
check(MusicPlayerPreroll(player!), "MusicPlayerPreroll")
check(MusicPlayerStart(player!), "MusicPlayerStart")

var aac = AudioStreamBasicDescription(mSampleRate: rate, mFormatID: kAudioFormatMPEG4AAC, mFormatFlags: 0, mBytesPerPacket: 0,
                                      mFramesPerPacket: 1024, mBytesPerFrame: 0, mChannelsPerFrame: 2, mBitsPerChannel: 0, mReserved: 0)
var file: ExtAudioFileRef?
check(ExtAudioFileCreateWithURL(URL(fileURLWithPath: args[2]) as CFURL, kAudioFileM4AType, &aac, nil,
                                AudioFileFlags.eraseFile.rawValue, &file), "creating \(args[2])")
check(ExtAudioFileSetProperty(file!, kExtAudioFileProperty_ClientDataFormat, UInt32(MemoryLayout<AudioStreamBasicDescription>.size), &format),
      "setting the file's client format")

let chunk: UInt32 = 512
let samples = UnsafeMutablePointer<Float>.allocate(capacity: Int(chunk) * 2)
var time = AudioTimeStamp()
time.mFlags = .sampleTimeValid
var rendered: Int64 = 0
while rendered < totalFrames {
    var buffers = AudioBufferList(mNumberBuffers: 1, mBuffers: AudioBuffer(mNumberChannels: 2, mDataByteSize: chunk * 8, mData: samples))
    var flags = AudioUnitRenderActionFlags()
    check(AudioUnitRender(output!, &flags, &time, 0, chunk, &buffers), "rendering")
    // The synth's mix can pass full scale; 6 dB of headroom keeps the loud passages from clipping.
    for i in 0..<Int(chunk) * 2 { samples[i] *= 0.5 }
    check(ExtAudioFileWrite(file!, chunk, &buffers), "writing")
    time.mSampleTime += Float64(chunk)
    rendered += Int64(chunk)
}
MusicPlayerStop(player!)
ExtAudioFileDispose(file!)
