import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { test } from 'node:test';
import { chromium } from 'bloodwright-core';
import { launchArgs } from '../launcher.js';

const executablePath = process.env.BLOODWRIGHT_TEST_CHROME;
const chromeTest = { skip: !executablePath && 'Set BLOODWRIGHT_TEST_CHROME for live Chrome tests', timeout: 30_000 };
const chromeOptions = { executablePath, engine: 'chromium', timeout: 10_000 };
const policy = '--autoplay-policy=no-user-gesture-required';

// The page starts playback itself: Playwright's `evaluate` would count as a user gesture.
async function playback(browser) {
  const clip = await readFile(new URL('./fixtures/clip.webm', import.meta.url));
  const html = `<video src="data:video/webm;base64,${clip.toString('base64')}"></video><script>
    (async () => {
      const video = document.querySelector('video');
      const audio = new AudioContext();
      const analyser = audio.createAnalyser();
      audio.createMediaElementSource(video).connect(analyser).connect(audio.destination);
      try {
        await video.play();
      } catch (error) {
        document.title = JSON.stringify({ error: error.name, audioContext: audio.state });
        return;
      }
      const samples = new Uint8Array(analyser.fftSize);
      let peak = 0;
      const sample = setInterval(() => {
        analyser.getByteTimeDomainData(samples);
        for (const value of samples) peak = Math.max(peak, Math.abs(value - 128));
      }, 20);
      video.onended = () => {
        clearInterval(sample);
        document.title = JSON.stringify({
          audioContext: audio.state, time: video.currentTime, muted: video.muted, peak,
          audioBytes: video.webkitAudioDecodedByteCount, frames: video.getVideoPlaybackQuality().totalVideoFrames,
        });
      };
    })();
  </script>`;
  const page = await browser.newPage();
  await page.goto('data:text/html,' + encodeURIComponent(html));
  await page.waitForFunction(() => document.title);
  return JSON.parse(await page.title());
}

test('autoplay and muteAudio are opt-in Chromium flags', () => {
  const args = (options, engine = 'chromium') => launchArgs(engine, '/tmp/profile', options);
  assert.ok(!args().includes(policy) && !args().includes('--mute-audio'));
  const flags = args({ autoplay: true, muteAudio: true, ignoreDefaultArgs: true });
  assert.ok(flags.includes(policy) && flags.includes('--mute-audio'));
  const blood = args({ autoplay: true, muteAudio: true }, 'blood');
  assert.ok(!blood.includes(policy) && !blood.includes('--mute-audio'));
});

test('blocks unmuted autoplay by default', chromeTest, async (t) => {
  const browser = await chromium.launch(chromeOptions);
  t.after(() => browser.close());
  assert.deepEqual(await playback(browser), { error: 'NotAllowedError', audioContext: 'suspended' });
});

for (const muteAudio of [false, true]) {
  test('plays HTML5 audio and video with autoplay, muteAudio: ' + muteAudio, chromeTest, async (t) => {
    const browser = await chromium.launch({ ...chromeOptions, autoplay: true, muteAudio });
    t.after(() => browser.close());
    const result = await playback(browser);
    assert.equal(result.audioContext, 'running');
    assert.equal(result.muted, false);
    assert.ok(result.time > 0.9, 'playback reached the end');
    assert.ok(result.peak > 0, 'decoded audio was not silent');
    assert.ok(result.audioBytes > 0 && result.frames > 0, 'audio and video were decoded');
  });
}
