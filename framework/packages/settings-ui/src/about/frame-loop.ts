export class FrameLoop {
    private frame = 0;
    private active = false;
    private sleeping = false;

    constructor(
        private readonly target: Element,
        private readonly render: (now: number) => boolean | void,
        private readonly hooks: { onStart?: () => void; onStop?: () => void } = {},
    ) {}

    resume(): void {
        if (!this.target.checkVisibility()) {
            return;
        }
        if (!this.active) {
            this.active = true;
            this.sleeping = false;
            document.addEventListener("visibilitychange", this.onVisibilityChange);
            this.hooks.onStart?.();
        }
        this.wake();
    }

    wake(): void {
        if (!this.active || this.frame !== 0 || document.hidden || !this.target.checkVisibility()) {
            return;
        }
        this.sleeping = false;
        const keepRunning = this.render(performance.now());
        if (keepRunning === false) {
            this.sleeping = true;
            return;
        }
        this.frame = requestAnimationFrame(this.tick);
    }

    stop(): void {
        if (this.frame !== 0) {
            cancelAnimationFrame(this.frame);
            this.frame = 0;
        }
        if (this.active) {
            this.active = false;
            this.sleeping = false;
            document.removeEventListener("visibilitychange", this.onVisibilityChange);
            this.hooks.onStop?.();
        }
    }

    private readonly onVisibilityChange = (): void => {
        if (!this.active) {
            return;
        }
        if (document.hidden) {
            if (this.frame !== 0) {
                cancelAnimationFrame(this.frame);
                this.frame = 0;
            }
        }
        else if (!this.sleeping) {
            this.wake();
        }
    };

    private readonly tick = (now: number): void => {
        this.frame = 0;
        if (!this.active || document.hidden) {
            return;
        }
        if (!this.target.checkVisibility()) {
            this.stop();
            return;
        }
        const keepRunning = this.render(now);
        if (keepRunning === false) {
            this.sleeping = true;
            return;
        }
        this.frame = requestAnimationFrame(this.tick);
    };
}
