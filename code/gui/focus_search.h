#pragma once

#include <algorithm>
#include <cmath>

// Compare measurements from one source only, after a confirmed stop.
// Travel is not known: an equal reverse pulse often only takes up gear play.
struct FocusSearch {
    static constexpr int limit = 13;
    int steps=0, sign=1, pulse=0, leg=0, flat=0, turns=0;
    double first=0, best=0, last=0, low=0;
    double goal=0;
    int initial=265;
    bool fromManual=false, stopOnPlateau=false;
    bool returning=false, opposite=false;
    enum Result { More, Peak, Plateau, Boundary, Uncertain };
    Result next(double value) {
        if(!steps){
            first=best=last=low=value;
            return move(initial);
        }
        const double prev=last;
        const double beforeBest=best;
        last=value;
        best=std::max(best,value);
        low=std::min(low,value);
        const double change=value/prev-1;
        flat=std::abs(change)<0.038?flat+1:0;
        // A previous, verified peak is usable only for the same static ROI.
        if(goal>0 && value>=goal*.94 && value>=best*.95)return Peak;
        if(steps>=limit)return result();
        // About 0.9 s of drive with no reliable slope. Do not hunt on
        // measurement noise after a pan. Explicit point focus can scan both ways.
        if(stopOnPlateau && !turns && steps>=3 && best<first*1.065 &&
           low>=first*.925 && value>=best*.93)return Plateau;
        // The old direction can still be visible on the first reversal
        // even after STOP. For a known manual offset, cross the dead travel
        // before using a downturn to decide that the direction was wrong.
        if(fromManual && !turns && leg<=2 && value>=first*.925 && value<first*1.06)
            return move(leg==1?385:230);
        if(returning){
            // We have sampled both sides of the candidate peak. Do not
            // leave it again once measured sharpness is close to the best.
            if(value>=best*.945)return result();
            if(flat>=4 || (leg>=3 && change<-.095)){
                if(turns>=3 || steps+3>limit)return Uncertain;
                return reverse(true);
            }
            return move(leg==1?315:(value<best*.8?245:150));
        }
        if(opposite){
            if(value>first*.955 && low<first*.85 && change>.07 && leg>=2 && value<=first)
                return result();
            // The first probe may have travelled away from the target.
            // Re-cross the starting point before exploring the other side.
            if(value>=beforeBest*.93){
                opposite=false;
                flat=0;
                return move(value>beforeBest*1.14?215:175);
            }
            if((leg>=6 && change<.04) || (leg>=2 && change<-.14) || (leg>=3 && change<-.10)){
                if(steps+3>limit)return Uncertain;
                return reverse(true);
            }
            return move(leg==1?340:(value<beforeBest*.86?270:185));
        }
        const bool gained=best>first*1.065;
        // Stay on the near side of a broad peak instead of crossing it and
        // paying the full reverse travel. Do not stop on the first flat step.
        if(gained && value>=best*.94 && (flat>=2 || change<-.015))return result();
        if(value<best*.934 || flat>=3 || (leg>=3 && value<best*.96)){
            if(turns==0 && !gained)return reverse(false);
            if(value>=best*.94)return result();
            return reverse(true);
        }
        if(steps>=limit-4)return result();
        if(flat&&!gained)return move(leg==1?390:270);
        if(change>.38)return move(190);
        if(change>.105)return move(270);
        return move(gained?125:205);
    }
    Result result() const {
        if(last<best*.94 || last<first*.96)return Uncertain;
        if(best<first*1.035)return Plateau;
        if(!returning && steps>=limit-4)return Boundary;
        return Peak;
    }
private:
    Result move(int ms){
        pulse=ms;++steps;++leg;return More;
    }
    Result reverse(bool recover){
        ++turns;sign=-sign;flat=0;leg=0;
        returning=recover;opposite=!recover;
        // Timed drive only, no position feedback. Take up some of the
        // measured play, then verify the response before another pulse.
        return move(685);
    }
};
