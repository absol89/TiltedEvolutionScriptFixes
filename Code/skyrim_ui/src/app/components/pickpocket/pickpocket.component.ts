import { Component, HostListener, NgZone, OnDestroy } from '@angular/core';

@Component({
  selector: 'app-pickpocket',
  templateUrl: './pickpocket.component.html',
  styleUrls: ['./pickpocket.component.scss'],
})
export class PickpocketComponent implements OnDestroy {
  choices: { slot: number; name: string }[] = [];
  private target = 0;
  private ticket = 0;
  private expiry?: ReturnType<typeof setTimeout>;

  private readonly show = (target: number, ticket: number, encoded: string) => {
    this.zone.run(() => {
      this.reset();
      this.target = target;
      this.ticket = ticket;
      this.choices = encoded.split(';').filter(Boolean).map(row => {
        const [slot, name] = row.split('|');
        return { slot: Number(slot), name };
      });
      // Leave time for the selection to reach the server before its ten-second deadline.
      this.expiry = setTimeout(() => this.close(), 9000);
    });
  };

  private readonly reset = () => {
    clearTimeout(this.expiry);
    this.choices = [];
    this.ticket = 0;
  };

  constructor(private readonly zone: NgZone) {
    skyrimtogether.on('pickpocketChoices', this.show);
    skyrimtogether.on('disconnect', this.reset);
  }

  take(slot: number): void {
    if (!this.ticket) return;
    skyrimtogether.pickpocketItem(this.target, this.ticket, slot);
    this.close();
  }

  @HostListener('window:keydown.escape')
  close(): void {
    if (!this.ticket) return;
    this.reset();
    skyrimtogether.closeInteractionWheel();
  }

  ngOnDestroy(): void {
    this.reset();
    skyrimtogether.off('pickpocketChoices', this.show);
    skyrimtogether.off('disconnect', this.reset);
  }
}
