#pragma once
// Frame pacing: how long after "the game finished the frame" to show it, in quarters of a frame. Too short: the GPU
// is not done in time. Too long: touches answer later, and the frames waiting for their time hold the swapchain's
// images. So this does not only grow the delay on a late frame; it counts the late frames at each delay and keeps
// the best one.
#include <cstdint>
struct PaceLevel
{
	// (Witcher 3: at most one period of delay. Frames held longer pile up in the system's queue: at 58 ms it
	// dropped 17-30% of them.)
	static constexpr int kMin = 2, kMax = 4, kWindow = 150, kSettle = 8, kForget = 40;
	int level = 4;
	int frames = -kSettle, late = 0, clean = 0, window = 0;
	double rate[kMax + 2] = {};
	int seen[kMax + 2] = {};          // the window (from 1) that measured it, 0: not known
	bool worthTrying(int l, double r) const
	{
		if (l < kMin || l > kMax) return false;
		return !seen[l] || window - seen[l] > kForget || rate[l] < r * 0.7;
	}
	// one frame on the screen, late or not; true: the delay changed
	bool frame(bool isLate)
	{
		if (++frames <= 0) return false;   // frames asked for with the delay before
		if (isLate) late++;
		if (frames < kWindow && late < 8) return false;
		double r = (double)late / frames;
		window++;
		rate[level] = r; seen[level] = window;
		frames = late = 0;
		int to = level;
		if (r > 0.02)
		{
			clean = 0;
			bool up = worthTrying(level + 1, r), down = worthTrying(level - 1, r);
			if (up && down && seen[level + 1] && seen[level - 1]) to = rate[level + 1] <= rate[level - 1] ? level + 1 : level - 1;
			else if (up) to = level + 1;
			else if (down) to = level - 1;
		}
		else if (++clean >= 4)
		{
			clean = 0;
			// even: a shorter delay answers touches sooner, if it is not known to be worse
			if (level > kMin && (!seen[level - 1] || window - seen[level - 1] > kForget || rate[level - 1] <= 0.01)) to = level - 1;
		}
		if (to == level) return false;
		level = to; frames = -kSettle; clean = 0;
		return true;
	}
};
