/*
 * imf2gba - IMF (AdLib / OPL2) music  ->  looping signed 8-bit PCM for VortaKeen (GBA)
 *
 * Renders Commander Keen 1-3 style IMF songs (560 Hz tick rate) through an
 * OPL2 emulator (ymfm, BSD-3-Clause, vendored in ./ymfm) and writes raw
 * signed 8-bit mono PCM that the GBA plays with Direct Sound A + DMA.
 *
 * Things this tool does on purpose:
 *  - Exact tempo.  The output rate is (560 * samples-per-tick) so one IMF tick
 *    is always an integer number of samples (default 19 -> 10640 Hz).
 *  - Seamless loops.  The song is rendered twice and only the second pass is
 *    kept, so notes that are still ringing at the end of the song are already
 *    present at the start of the capture.  The resampler then treats the
 *    capture as circular, so the join is continuous.
 *  - A pad of the first PAD samples of the loop is appended to every track.
 *    The runtime may be a few samples late when it restarts the DMA, and this
 *    guarantees it never plays into whatever happens to follow in the ROM.
 *  - Generates music/VK_MUSIC.h and music/VK_MusicData.s for the game build.
 *
 * Build:   g++ -O2 -std=c++14 imf2gba.cpp ymfm/ymfm_opl.cpp ymfm/ymfm_adpcm.cpp \
 *              ymfm/ymfm_pcm.cpp -o imf2gba
 * Usage:   imf2gba [options] song1.imf song2.imf ...   (see --help)
 *
 * Part of VortaKeen. This file is released under the same terms as VortaKeen.
 */

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <string>
#include <vector>
#include <algorithm>

#include "ymfm/ymfm_opl.h"

namespace {

const double   kImfRate    = 560.0;          // Keen 1-3 IMF tick rate
const uint32_t kOplClock   = 3579545;        // standard AdLib crystal
const double   kGbaClock   = 16777216.0;     // GBA CPU clock

struct ImfEvent { uint8_t reg, val; uint16_t delay; };

struct Options {
	int    spt        = 19;      // samples per IMF tick  (rate = 560 * spt)
	int    pad        = 512;     // samples of loop-start copied to the end
	double target_rms = 0.18;    // normalise every song to this RMS (0..1 of full scale)
	double peak_limit = 0.95;    // ...but never let the peak exceed this
	double gain_db    = 0.0;     // extra global gain
	std::string pcm_dir = "pcm";
	std::string header;          // e.g. ../../music/VK_MUSIC.h
	std::string asm_file;        // e.g. ../../music/VK_MusicData.s
	std::string asm_prefix = "music/pcm/";   // path used by .incbin (relative to the build dir)
	std::string wav_dir;         // optional 16-bit previews
};

struct Track {
	std::string name;
	uint32_t    ticks = 0;
	uint32_t    loop_samples = 0;     // length of one loop
	uint32_t    file_samples = 0;     // loop + pad
	double      rms = 0, peak = 0, gain = 0;
};

class NullInterface : public ymfm::ymfm_interface {};

bool read_file(const std::string &path, std::vector<uint8_t> &out)
{
	FILE *f = fopen(path.c_str(), "rb");
	if (!f) return false;
	fseek(f, 0, SEEK_END);
	long n = ftell(f);
	fseek(f, 0, SEEK_SET);
	out.resize(n);
	size_t got = fread(out.data(), 1, n, f);
	fclose(f);
	return got == (size_t)n;
}

// Type-1 IMF: u16 byte-length, then events.  Type-0: events only.
bool parse_imf(const std::vector<uint8_t> &d, std::vector<ImfEvent> &ev, bool &type1)
{
	if (d.size() < 4) return false;
	uint32_t n = d[0] | (d[1] << 8);
	size_t start = 0, end = d.size();
	type1 = (n != 0 && (n % 4) == 0 && n <= d.size() - 2);
	if (type1) { start = 2; end = 2 + n; }
	for (size_t i = start; i + 4 <= end; i += 4) {
		ImfEvent e;
		e.reg = d[i]; e.val = d[i + 1];
		e.delay = d[i + 2] | (d[i + 3] << 8);
		ev.push_back(e);
	}
	return !ev.empty();
}

// One pass of the song through the chip, appending native-rate samples.
// 'tick_origin' is the global tick count so that fractional sample positions stay exact.
void render_pass(ymfm::ym3812 &chip, const std::vector<ImfEvent> &ev, double native_rate,
                 uint64_t &native_pos, uint64_t tick_origin, std::vector<float> *capture)
{
	std::vector<ymfm::ym3812::output_data> buf;
	uint64_t ticks = tick_origin;
	for (const ImfEvent &e : ev) {
		chip.write_address(e.reg);
		chip.write_data(e.val);
		ticks += e.delay;
		uint64_t target = (uint64_t)llround((double)ticks * native_rate / kImfRate);
		if (target > native_pos) {
			uint32_t n = (uint32_t)(target - native_pos);
			buf.resize(n);
			chip.generate(buf.data(), n);
			if (capture)
				for (uint32_t i = 0; i < n; i++) capture->push_back(buf[i].data[0] / 32768.0f);
			native_pos = target;
		}
	}
}

double bessel_i0(double x)
{
	double sum = 1, term = 1;
	for (int k = 1; k < 40; k++) { term *= (x / (2.0 * k)) * (x / (2.0 * k)); sum += term; }
	return sum;
}

// Circular band-limited resample of 'in' (length L) to M samples.
std::vector<float> resample_circular(const std::vector<float> &in, uint32_t M)
{
	const size_t L = in.size();
	const double scale = (double)L / (double)M;      // native samples per output sample (>1)
	const double fc    = 0.5 / scale * 0.90;          // cutoff, cycles per native sample
	const double lobes = 14.0;                        // sinc lobes each side
	const double half  = lobes / (2.0 * fc);          // kernel half width in native samples
	const double beta  = 7.5;                         // Kaiser beta (~ -70 dB stopband)
	const double i0b   = bessel_i0(beta);

	// kernel lookup table, 128 steps per native sample
	const int STEPS = 128;
	const int tablen = (int)std::ceil(half) * STEPS + 2;
	std::vector<double> k(tablen);
	for (int i = 0; i < tablen; i++) {
		double d = (double)i / STEPS;
		double x = 2.0 * fc * d;
		double s = (x == 0) ? 1.0 : std::sin(M_PI * x) / (M_PI * x);
		double r = d / half;
		double w = (r >= 1.0) ? 0.0 : bessel_i0(beta * std::sqrt(1.0 - r * r)) / i0b;
		k[i] = 2.0 * fc * s * w;
	}

	std::vector<float> out(M);
	const long ihalf = (long)std::ceil(half);
	for (uint32_t j = 0; j < M; j++) {
		double x = (double)j * scale;
		long   c = (long)std::floor(x);
		double acc = 0;
		for (long i = c - ihalf; i <= c + ihalf + 1; i++) {
			double d = std::fabs(x - (double)i);
			double fpos = d * STEPS;
			int    ip = (int)fpos;
			if (ip + 1 >= tablen) continue;
			double kv = k[ip] + (k[ip + 1] - k[ip]) * (fpos - ip);
			long idx = i % (long)L; if (idx < 0) idx += L;
			acc += in[idx] * kv;
		}
		out[j] = (float)acc;
	}
	return out;
}

void write_wav16(const std::string &path, const std::vector<int16_t> &s, uint32_t rate)
{
	FILE *f = fopen(path.c_str(), "wb");
	if (!f) return;
	uint32_t dl = (uint32_t)s.size() * 2, rl = dl + 36, fs = 16, br = rate * 2;
	uint16_t fmt = 1, ch = 1, ba = 2, bits = 16;
	fwrite("RIFF", 1, 4, f); fwrite(&rl, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f); fwrite(&fs, 4, 1, f);
	fwrite(&fmt, 2, 1, f); fwrite(&ch, 2, 1, f); fwrite(&rate, 4, 1, f); fwrite(&br, 4, 1, f);
	fwrite(&ba, 2, 1, f); fwrite(&bits, 2, 1, f); fwrite("data", 1, 4, f); fwrite(&dl, 4, 1, f);
	fwrite(s.data(), 2, s.size(), f);
	fclose(f);
}

std::string base_name(const std::string &path)
{
	size_t s = path.find_last_of("/\\");
	std::string n = (s == std::string::npos) ? path : path.substr(s + 1);
	size_t dot = n.find_last_of('.');
	if (dot != std::string::npos) n = n.substr(0, dot);
	std::string out;
	for (char c : n) out += (isalnum((unsigned char)c) ? (char)tolower((unsigned char)c) : '_');
	return out;
}

std::string upper(std::string s) { for (char &c : s) c = (char)toupper((unsigned char)c); return s; }

void usage()
{
	puts("imf2gba [options] song.imf [song2.imf ...]\n"
	     "  --spt N          samples per IMF tick (rate = 560*N). default 19 (10640 Hz)\n"
	     "  --pad N          pad samples appended to every track. default 512\n"
	     "  --rms X          target RMS (0..1). default 0.18\n"
	     "  --peak X         peak limit (0..1). default 0.95\n"
	     "  --gain DB        extra global gain in dB. default 0\n"
	     "  --pcm-dir DIR    where to write the .pcm files. default ./pcm\n"
	     "  --header FILE    write the C header (VK_MUSIC.h)\n"
	     "  --asm FILE       write the assembly file that .incbin's the PCM\n"
	     "  --asm-prefix P   path prefix used inside the .incbin lines. default music/pcm/\n"
	     "  --wav-dir DIR    also write 16-bit .wav previews of exactly what the GBA will play\n");
}

} // namespace

int main(int argc, char **argv)
{
	Options opt;
	std::vector<std::string> files;
	for (int i = 1; i < argc; i++) {
		std::string a = argv[i];
		auto need = [&](const char *what) -> const char * {
			if (i + 1 >= argc) { fprintf(stderr, "missing value for %s\n", what); exit(1); }
			return argv[++i];
		};
		if      (a == "--spt")        opt.spt = atoi(need("--spt"));
		else if (a == "--pad")        opt.pad = atoi(need("--pad"));
		else if (a == "--rms")        opt.target_rms = atof(need("--rms"));
		else if (a == "--peak")       opt.peak_limit = atof(need("--peak"));
		else if (a == "--gain")       opt.gain_db = atof(need("--gain"));
		else if (a == "--pcm-dir")    opt.pcm_dir = need("--pcm-dir");
		else if (a == "--header")     opt.header = need("--header");
		else if (a == "--asm")        opt.asm_file = need("--asm");
		else if (a == "--asm-prefix") opt.asm_prefix = need("--asm-prefix");
		else if (a == "--wav-dir")    opt.wav_dir = need("--wav-dir");
		else if (a == "--help" || a == "-h") { usage(); return 0; }
		else files.push_back(a);
	}
	if (files.empty()) { usage(); return 1; }

	const uint32_t out_rate = (uint32_t)(kImfRate * opt.spt);
	const uint32_t cycles   = (uint32_t)llround(kGbaClock / out_rate);
	const double   real_rate = kGbaClock / cycles;
	printf("Output rate %u Hz, GBA timer period %u cycles (actual %.2f Hz, %.3f%% off)\n",
	       out_rate, cycles, real_rate, (real_rate / out_rate - 1.0) * 100.0);

	std::vector<Track> tracks;
	uint64_t total_bytes = 0;
	uint32_t rng = 0x12345678;
	auto rnd = [&]() { rng = rng * 1664525u + 1013904223u; return (rng >> 8) / 16777216.0; };

	for (const std::string &path : files) {
		std::vector<uint8_t> data;
		if (!read_file(path, data)) { fprintf(stderr, "can't read %s\n", path.c_str()); return 1; }
		std::vector<ImfEvent> ev; bool type1;
		if (!parse_imf(data, ev, type1)) { fprintf(stderr, "%s: not a usable IMF\n", path.c_str()); return 1; }

		Track t; t.name = base_name(path);
		for (auto &e : ev) t.ticks += e.delay;

		// --- render: pass 1 warms the chip up (discarded), pass 2 is captured ---
		NullInterface intf;
		ymfm::ym3812 chip(intf);
		chip.reset();
		chip.write_address(0x01); chip.write_data(0x20);   // waveform select enable
		const double native_rate = (double)chip.sample_rate(kOplClock);
		uint64_t pos = 0;
		render_pass(chip, ev, native_rate, pos, 0, nullptr);
		std::vector<float> native;
		uint64_t pos2 = 0;
		render_pass(chip, ev, native_rate, pos2, 0, &native);
		if (native.size() < 16) { fprintf(stderr, "%s: song is empty\n", path.c_str()); return 1; }

		// --- resample (circular) to the GBA rate ---
		t.loop_samples = t.ticks * opt.spt;
		std::vector<float> pcm = resample_circular(native, t.loop_samples);

		// --- loudness: equalise RMS across songs, protect against clipping ---
		double sum2 = 0, peak = 0;
		for (float v : pcm) { sum2 += (double)v * v; peak = std::max(peak, (double)std::fabs(v)); }
		t.rms = std::sqrt(sum2 / pcm.size()); t.peak = peak;
		double g = std::min(opt.target_rms / std::max(t.rms, 1e-9), opt.peak_limit / std::max(peak, 1e-9));
		g *= std::pow(10.0, opt.gain_db / 20.0);
		t.gain = g;

		// --- quantise to signed 8-bit with TPDF dither ---
		std::vector<int8_t> q(t.loop_samples + opt.pad);
		for (uint32_t i = 0; i < t.loop_samples; i++) {
			double v = pcm[i] * g * 127.0 + (rnd() - rnd());
			long r = lround(v);
			q[i] = (int8_t)std::max(-128L, std::min(127L, r));
		}
		for (int i = 0; i < opt.pad; i++) q[t.loop_samples + i] = q[i % t.loop_samples];
		t.file_samples = (uint32_t)q.size();

		std::string out = opt.pcm_dir + "/" + t.name + ".pcm";
		FILE *f = fopen(out.c_str(), "wb");
		if (!f) { fprintf(stderr, "can't write %s (does the directory exist?)\n", out.c_str()); return 1; }
		fwrite(q.data(), 1, q.size(), f);
		fclose(f);
		total_bytes += q.size();

		if (!opt.wav_dir.empty()) {
			std::vector<int16_t> w(t.loop_samples);
			for (uint32_t i = 0; i < t.loop_samples; i++) w[i] = (int16_t)(q[i] * 256);
			write_wav16(opt.wav_dir + "/" + t.name + ".wav", w, out_rate);
		}

		printf("%-10s type-%d  %5u ticks  %6.1f s  %8u samples  rms %.3f peak %.3f -> gain x%.2f\n",
		       t.name.c_str(), type1 ? 1 : 0, t.ticks, t.ticks / kImfRate, t.loop_samples, t.rms, t.peak, t.gain);
		tracks.push_back(t);
	}
	printf("Total PCM: %.2f MB for %zu tracks\n", total_bytes / 1048576.0, tracks.size());

	// --- C header ---
	if (!opt.header.empty()) {
		FILE *h = fopen(opt.header.c_str(), "w");
		if (!h) { fprintf(stderr, "can't write %s\n", opt.header.c_str()); return 1; }
		fprintf(h, "// Music data for VortaKeen - GENERATED by tools/vkmusic/imf2gba, do not edit by hand.\n"
		           "#ifndef __VK_MUSIC_DATA__\n#define __VK_MUSIC_DATA__\n\n"
		           "#define VKM_NONE -1\n\n"
		           "// GBA CPU cycles between samples (Timer0 reload = 65536 - this)\n"
		           "#define VK_MUSIC_SAMPLE_CYCLES %u\n"
		           "// Samples of the loop start that are duplicated after the end of every track\n"
		           "#define VK_MUSIC_PAD_SAMPLES %d\n"
		           "// The PCM uses most of the 8-bit range, so the game plays it at 50%% Direct Sound volume.\n"
		           "// Nominal sample rate the PCM was rendered at\n"
		           "#define VK_MUSIC_RATE %u\n\n", cycles, opt.pad, out_rate);
		for (size_t i = 0; i < tracks.size(); i++)
			fprintf(h, "#define VKM_%-12s %zu\t// %.1f s\n", upper(tracks[i].name).c_str(), i, tracks[i].ticks / kImfRate);
		fprintf(h, "#define VKM_COUNT %zu\n\n", tracks.size());
		for (auto &t : tracks)
			fprintf(h, "extern const signed char VKM_PCM_%s[];\n", upper(t.name).c_str());
		fprintf(h, "\n// { data, loop length in samples }\n#define VK_MUSIC_TABLE_INIT { \\\n");
		for (size_t i = 0; i < tracks.size(); i++)
			fprintf(h, "\t{ VKM_PCM_%s, %u }%s \\\n", upper(tracks[i].name).c_str(), tracks[i].loop_samples,
			        i + 1 < tracks.size() ? "," : "");
		fprintf(h, "}\n\n#endif\n");
		fclose(h);
	}
	// --- assembly file with the .incbin lines ---
	if (!opt.asm_file.empty()) {
		FILE *s = fopen(opt.asm_file.c_str(), "w");
		if (!s) { fprintf(stderr, "can't write %s\n", opt.asm_file.c_str()); return 1; }
		fprintf(s, "@ Music data for VortaKeen - GENERATED by tools/vkmusic/imf2gba, do not edit by hand.\n"
		           "@ Raw signed 8-bit PCM, 4-byte aligned so the DMA can fetch whole words.\n\n"
		           "\t.section .rodata.vkmusic,\"a\"\n\t.align 2\n\n");
		for (auto &t : tracks)
			fprintf(s, "\t.global VKM_PCM_%s\nVKM_PCM_%s:\n\t.incbin \"%s%s.pcm\"\n\t.align 2\n\n",
			        upper(t.name).c_str(), upper(t.name).c_str(), opt.asm_prefix.c_str(), t.name.c_str());
		fclose(s);
	}
	return 0;
}
