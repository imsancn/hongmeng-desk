// SPDX-License-Identifier: AGPL-3.0-only
import { tr } from '../shared/Language'
import { DEFAULT_TRANSPARENCY, StreamReading } from './StreamMeter'

@Component
export struct StreamMonitor {
  @Prop reading: StreamReading = new StreamReading()
  @Prop transport: string = ''
  @Prop resolution: string = ''
  @Prop rttMs: number = -1
  @Prop transparency: number = DEFAULT_TRANSPARENCY
  @Prop compact: boolean = false

  // Read the current value inside the Text render callback so a new sample
  // updates the row without rebuilding the panel or the video viewport.
  @Builder
  Metric(label: string, value: () => string) {
    Row({ space: 4 }) {
      Text(label).fontSize(11).fontColor('#BAD0DA')
      Text(value()).fontFamily('monospace').fontSize(12).fontColor('#FFFFFF')
        .fontWeight(FontWeight.Medium).textAlign(TextAlign.End).layoutWeight(1)
        .minFontSize(10).maxFontSize(12).maxLines(1)
    }.height(17).width('100%')
  }

  build() {
    Column({ space: 2 }) {
      if (!this.compact) {
        Row({ space: 6 }) {
          Circle().width(6).height(6).fill('#55E3BF')
          Text(this.reading.elapsed).fontFamily('monospace').fontSize(14)
            .fontWeight(FontWeight.Medium).fontColor('#F5FFFC').maxLines(1)
        }.width('100%').height(19)
        Text(this.transport).fontSize(11).fontColor('#8BE4D1').width('100%').maxLines(1)
        Divider().color('#38D5E3EF').margin({ top: 3, bottom: 3 })
      }
      this.Metric(tr('帧率'), () => this.reading.submitFps + ' fps')
      this.Metric(tr('码率'), () => this.reading.mbps + ' Mbps')
      this.Metric('RTT', () => this.rttMs >= 0 ? this.rttMs + ' ms' : '—')
      if (!this.compact) {
        this.Metric(tr('帧间隔'), () => this.reading.frameMs === '—' ? '—' : this.reading.frameMs + ' ms')
        this.Metric(tr('丢帧'), () => this.reading.dropped.toString())
        this.Metric(tr('分辨率'), () => this.resolution)
      }
    }
    .id('stream-monitor').width(148).padding({ top: 8, bottom: 8, left: 10, right: 10 })
    .margin({ right: this.compact ? 6 : 12, bottom: this.compact ? 6 : 12 }).borderRadius(9)
    .backgroundColor('#0C1924').border({ width: 1, color: '#35D5E3EF' })
    .opacity((100 - this.transparency) / 100)
    // Neither the panel nor its Text children may intercept remote pointer input.
    .hitTestBehavior(HitTestMode.BLOCK_DESCENDANTS)
    .focusable(false)
  }
}
